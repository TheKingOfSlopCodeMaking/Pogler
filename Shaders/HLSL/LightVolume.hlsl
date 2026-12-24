// LightVolume.hlsl - indirect light in a volume of 10 cm cells (see Engine/Renderer/LightVolume.h).
//
// CSUpload writes changed chunks into the scene textures. CSTrace sends rays from the air cells
// next to surfaces through the scene and accumulates what they see: glowing materials, sunlit
// surfaces, the sky, and light that surfaces received earlier (so bounces add up over frames).
// Lamps are too small to be found by chance. What each would give without anything in between is
// summed up exactly; rays only find out how much of it is blocked, so open places have no noise.

#include "Lighting.hlsli"

#define LIGHT_ROOT_SIGNATURE \
    "CBV(b0), SRV(t0), SRV(t3), DescriptorTable(SRV(t1, numDescriptors = 2, flags = DESCRIPTORS_VOLATILE)), " \
    "DescriptorTable(UAV(u0, numDescriptors = 4, flags = DESCRIPTORS_VOLATILE))"

cbuffer LightConstants : register(b0)
{
    int3   g_WindowOrigin;  // first cell of the window, modulo the volume size
    uint   g_Frame;
    float3 g_Horizon;
    float  g_SunIntensity;
    float3 g_Zenith;
    uint   g_LampCount;     // entries of g_Lamps
    float3 g_ToSun;
    uint   g_Rays;          // per cell and visit
    float3 g_SunColor;
    float  g_Padding;
    int3   g_Cells;         // size of the volume; powers of two
    float  g_Padding2;
};

// Glowing cells close together (see voxel::GlowBlock). Window cells; may lie outside the window.
struct Lamp
{
    float3 center;
    uint   emission; // see DecodeEmission
    float3 halfSize;
    float  padding;
    float3 area;     // cells^2 seen along x, y, z
    float  padding2;
};
StructuredBuffer<Lamp> g_Lamps : register(t3);

// CSUpload: per updated slot 4 header words (slot x | y << 8 | z << 16, 1 = other chunk than before,
//           1 = has data, 0) followed by 512 albedo and 512 emission words.
// CSTrace:  one word per slot to trace: slot | visits averaged at most << 24.
StructuredBuffer<uint> g_Input : register(t0);

Texture3D<float4> g_Albedo   : register(t1); // sqrt(color), coverage
Texture3D<uint>   g_Emission : register(t2); // shared-exponent color, see DecodeEmission

RWTexture3D<float4> g_AlbedoOut   : register(u0);
RWTexture3D<uint>   g_EmissionOut : register(u1);
RWTexture3D<float4> g_Light       : register(u2); // rgb = mean radiance * weight, a = weight
RWTexture3D<float4> g_Direction   : register(u3); // xyz = mean of luminance * direction, * weight; w = visits

static const uint kWordsPerUpload = 4 + 1024;

float3 DecodeEmission(uint v)
{
    return float3(v & 511u, (v >> 9) & 511u, (v >> 18) & 511u) * exp2(float(v >> 27) - 24.0);
}

int3 SlotOf(uint packed) { return int3(packed & 0xFF, (packed >> 8) & 0xFF, (packed >> 16) & 0xFF); }

[RootSignature(LIGHT_ROOT_SIGNATURE)]
[numthreads(8, 8, 8)]
void CSUpload(uint3 group : SV_GroupID, uint3 id : SV_GroupThreadID)
{
    const uint base = group.x * kWordsPerUpload;
    const int3 cell = SlotOf(g_Input[base]) * 8 + int3(id);
    uint albedo = 0, emission = 0;
    if (g_Input[base + 2] != 0)
    {
        const uint index = id.x + 8 * (id.z + 8 * id.y);
        albedo = g_Input[base + 4 + index];
        emission = g_Input[base + 4 + 512 + index];
    }
    g_AlbedoOut[cell] = float4(albedo & 0xFF, (albedo >> 8) & 0xFF, (albedo >> 16) & 0xFF, albedo >> 24) / 255.0;
    g_EmissionOut[cell] = emission;
    if (g_Input[base + 1] != 0)
    {
        g_Light[cell] = 0.0;
        g_Direction[cell] = 0.0;
    }
    else
    {
        // Same place, changed content: what is known is a good start, but adapt quickly.
        float4 d = g_Direction[cell];
        d.w = min(d.w, 10.0);
        g_Direction[cell] = d;
    }
}

// PCG random numbers.
static uint s_random;
float Random()
{
    s_random = s_random * 747796405u + 2891336453u;
    uint w = ((s_random >> ((s_random >> 28) + 4)) ^ s_random) * 277803737u;
    w = (w >> 22) ^ w;
    return float(w >> 8) * (1.0 / 16777216.0);
}

int3 Texel(int3 windowCell) { return (windowCell + g_WindowOrigin) & (g_Cells - 1); }

struct Hit
{
    bool  found;
    int3  cell;     // window cell that was hit
    int3  before;   // air cell in front of it
    float3 normal;
};

// Walks the cells from `origin` (window cells); a cell stops the ray with the probability of its
// coverage, so thin things cast thin shadows on average. Reaching `target`, or something glowing
// between `low` and `high`, counts as no hit.
Hit March(float3 origin, float3 dir, int maxSteps, int3 target, int3 low, int3 high)
{
    Hit hit;
    hit.found = false;
    hit.normal = 0.0;
    int3 cell = int3(floor(origin));
    hit.cell = cell;
    hit.before = cell;
    const float3 inv = 1.0 / max(abs(dir), 1e-6);
    const int3 stepDir = int3(dir.x >= 0.0 ? 1 : -1, dir.y >= 0.0 ? 1 : -1, dir.z >= 0.0 ? 1 : -1);
    const float3 inCell = origin - float3(cell);
    float3 next = float3(dir.x >= 0.0 ? 1.0 - inCell.x : inCell.x, dir.y >= 0.0 ? 1.0 - inCell.y : inCell.y,
                         dir.z >= 0.0 ? 1.0 - inCell.z : inCell.z) * inv;
    [loop] for (int i = 0; i < maxSteps; ++i)
    {
        const int3 previous = cell;
        float3 normal = 0.0;
        if (next.x < next.y && next.x < next.z) { cell.x += stepDir.x; next.x += inv.x; normal.x = -stepDir.x; }
        else if (next.y < next.z)               { cell.y += stepDir.y; next.y += inv.y; normal.y = -stepDir.y; }
        else                                    { cell.z += stepDir.z; next.z += inv.z; normal.z = -stepDir.z; }
        if (any(cell < 0) || any(cell >= g_Cells) || all(cell == target))
        {
            return hit;
        }
        const float cover = g_Albedo[Texel(cell)].a;
        if (cover > 0.0 && (cover > 0.99 || Random() < cover))
        {
            if (all(cell >= low) && all(cell <= high) && g_Emission[Texel(cell)] != 0)
            {
                return hit;
            }
            hit.found = true;
            hit.cell = cell;
            hit.before = previous;
            hit.normal = normal;
            return hit;
        }
    }
    return hit;
}

static const int3 kNoTarget = int3(-1, -1, -1);

float Luminance(float3 c) { return dot(c, float3(0.2126, 0.7152, 0.0722)); }

// What a lamp gives here if nothing is in between: its share of the mean radiance over all directions.
float3 LampGives(Lamp lamp, float3 from)
{
    const float3 to = lamp.center - from;
    const float d2 = max(dot(to, to), 0.05);
    const float area = dot(abs(to), lamp.area) / sqrt(d2);
    // Share of the sphere that a disk of that area covers.
    const float x = area / (3.1415927 * d2);
    const float s = sqrt(1.0 + x);
    return DecodeEmission(lamp.emission) * (0.5 * x / (s * (s + 1.0)));
}

static const uint kLampRays = 3;

// Most lamps are far away and give about the same to all 512 cells of a block: those are weighed once
// per block. Only the few strong ones are weighed again for every cell.
static const uint kMaxStrong = 24;
groupshared float gs_weight[512];  // at the middle of the block; after SortLamps the running sum of the weak ones
groupshared uint  gs_strong[kMaxStrong];
groupshared uint  gs_strongCount;
groupshared float gs_weakTotal;

// By one thread, between two barriers.
void SortLamps()
{
    float total = 0.0;
    uint i;
    [loop] for (i = 0; i < g_LampCount; ++i)
    {
        total += gs_weight[i];
    }
    uint strong = 0;
    float weak = 0.0;
    [loop] for (i = 0; i < g_LampCount; ++i)
    {
        const float w = gs_weight[i];
        if (w > total * 0.012 && strong < kMaxStrong)
        {
            gs_strong[strong++] = i;
        }
        else
        {
            weak += w;
        }
        gs_weight[i] = weak;
    }
    gs_strongCount = strong;
    gs_weakTotal = weak;
}

// Light of all lamps: the sum of what they give, times how many of the rays sent to some of them
// (more often to those that give more) get through. Adds to `sum` and `towards` (luminance * direction).
void LampLight(int3 cell, inout float3 sum, inout float3 towards)
{
    const float3 middle = float3(cell) + 0.5;
    float strongTotal = 0.0;
    float running[kMaxStrong];
    uint i;
    [loop] for (i = 0; i < gs_strongCount; ++i)
    {
        strongTotal += Luminance(LampGives(g_Lamps[gs_strong[i]], middle));
        running[i] = strongTotal;
    }
    const float total = strongTotal + gs_weakTotal;
    if (total <= 1e-7)
    {
        return;
    }
    const float share = total / float(kLampRays);
    const float offset = Random();
    [loop] for (uint k = 0; k < kLampRays; ++k)
    {
        const float at = share * (float(k) + offset);
        uint index = 0;
        float weight = 0.0; // what the choice was based on
        if (at < strongTotal || gs_weakTotal <= 0.0)
        {
            uint j = 0;
            [loop] while (j + 1 < gs_strongCount && running[j] <= at) { ++j; }
            index = gs_strong[j];
            weight = running[j] - (j > 0 ? running[j - 1] : 0.0);
        }
        else
        {
            // First lamp whose running sum passes the point.
            const float rest = at - strongTotal;
            uint low = 0, high = g_LampCount - 1;
            [loop] while (low < high)
            {
                const uint mid = (low + high) / 2;
                if (gs_weight[mid] > rest) { high = mid; } else { low = mid + 1; }
            }
            index = low;
            weight = gs_weight[low] - (low > 0 ? gs_weight[low - 1] : 0.0);
        }
        if (weight <= 0.0)
        {
            continue;
        }
        const Lamp lamp = g_Lamps[index];
        const float3 light = LampGives(lamp, middle) * (share / weight);
        const float3 from = float3(cell) + float3(Random(), Random(), Random());
        const float3 aim = lamp.center + (float3(Random(), Random(), Random()) * 2.0 - 1.0) * lamp.halfSize * 0.98;
        const float3 dir = normalize(aim - from + 1e-4);
        const int3 target = int3(floor(aim));
        if (all(target == cell) || !March(from, dir, 400, target, int3(floor(lamp.center - lamp.halfSize + 0.01)),
                                          int3(floor(lamp.center + lamp.halfSize - 0.01))).found)
        {
            sum += light;
            towards += dir * Luminance(light);
        }
    }
}

[RootSignature(LIGHT_ROOT_SIGNATURE)]
[numthreads(8, 8, 8)]
void CSTrace(uint3 group : SV_GroupID, uint3 id : SV_GroupThreadID, uint thread : SV_GroupIndex)
{
    const int3 texel = SlotOf(g_Input[group.x]) * 8 + int3(id);
    const int3 cell = (texel - g_WindowOrigin + g_Cells) & (g_Cells - 1);
    gs_weight[thread] = thread < g_LampCount ? Luminance(LampGives(g_Lamps[thread], float3(cell - int3(id)) + 4.0)) : 0.0;
    GroupMemoryBarrierWithGroupSync();
    if (thread == 0)
    {
        SortLamps();
    }
    GroupMemoryBarrierWithGroupSync();
    const float cover = g_Albedo[texel].a;
    if (cover > 0.99)
    {
        // Both: a direction left from before the cell was filled would be mixed into its neighbours'
        // light at full weight, and those cut by the surface count only 0.02 (bright dots at night).
        g_Light[texel] = 0.0;
        g_Direction[texel] = 0.0;
        return;
    }
    // Only cells that surfaces can look up: next to something solid.
    bool useful = cover > 0.0;
    [loop] for (int i = 0; i < 27 && !useful; ++i)
    {
        const int3 q = cell + int3(i % 3, (i / 3) % 3, i / 9) - 1;
        useful = all(q >= 0) && all(q < g_Cells) && g_Albedo[Texel(q)].a > 0.0;
    }
    if (!useful)
    {
        return;
    }

    s_random = (texel.x * 73856093u) ^ (texel.y * 19349663u) ^ (texel.z * 83492791u) ^ (g_Frame * 2654435761u);
    float3 sum = 0.0;
    float3 towards = 0.0;
    const float turn = Random();
    [loop] for (uint r = 0; r < g_Rays; ++r)
    {
        // Spread evenly over the sphere, turned and jittered per visit.
        const float u = (float(r) + Random()) / float(g_Rays);
        const float phi = 6.2831853 * frac(turn + float(r) * 0.61803399 + Random() * 0.2);
        const float y = 1.0 - 2.0 * u;
        const float s = sqrt(saturate(1.0 - y * y));
        const float3 dir = float3(s * cos(phi), y, s * sin(phi));

        const Hit hit = March(float3(cell) + float3(Random(), Random(), Random()), dir, 220, kNoTarget, 0, -1);
        float3 radiance;
        if (hit.found)
        {
            const int3 at = Texel(hit.cell);
            const float3 root = g_Albedo[at].rgb;
            // Light the hit surface received so far.
            const int3 front = Texel(hit.before);
            const float4 known = g_Light[front];
            float3 received = 0.0;
            if (known.a > 0.0)
            {
                received = LightTowards(known.rgb / known.a, g_Direction[front].xyz / known.a, hit.normal);
            }
            const float facing = dot(hit.normal, g_ToSun);
            if (facing > 0.0 && g_SunIntensity > 0.0)
            {
                const float3 from = float3(hit.before) + float3(Random(), Random(), Random());
                if (!March(from, g_ToSun, 160, kNoTarget, 0, -1).found)
                {
                    received += g_SunColor * g_SunIntensity * facing;
                }
            }
            radiance = root * root * received; // its glow is covered by LampLight
        }
        else
        {
            radiance = SkyRadiance(dir, g_Horizon, g_Zenith) * kSkyLight;
        }
        sum += radiance;
        const float l = Luminance(radiance);
        towards += dir * l;
    }
    // What arrives here on average so far, in this cell and around it.
    static const int3 kNeighbors[6] = {int3(1, 0, 0), int3(-1, 0, 0), int3(0, 1, 0), int3(0, -1, 0), int3(0, 0, 1), int3(0, 0, -1)};
    float4 around = 0.0;
    float3 aroundDirection = 0.0;
    [unroll] for (int k = 0; k < 6; ++k)
    {
        const int3 q = cell + kNeighbors[k];
        if (all(q >= 0) && all(q < g_Cells))
        {
            around += g_Light[Texel(q)];
            aroundDirection += g_Direction[Texel(q)].xyz;
        }
    }
    float4 light = g_Light[texel];
    float3 mean = sum / float(g_Rays);
    float3 direction = towards / float(g_Rays); // brightness times direction
    LampLight(cell, mean, direction);

    // Cells cut by a surface see both of its sides: hardly use them where open ones are near.
    const float weight = cover > 0.0 ? 0.02 : 1.0;
    float4 dir4 = g_Direction[texel];
    const float visits = min(dir4.w, float(g_Input[group.x] >> 24)) + 1.0;
    const float blend = light.a > 0.0 ? 1.0 / visits : 1.0;
    float3 oldLight = light.a > 0.0 ? light.rgb / light.a : 0.0;
    float3 oldDirection = light.a > 0.0 ? dir4.xyz / light.a : 0.0;
    // Mixing in a little of the open neighbours evens out noise over a few cells.
    if (around.a > 0.5 && light.a > 0.0)
    {
        static const float kShare = 0.12;
        oldLight = lerp(oldLight, around.rgb / around.a, kShare);
        oldDirection = lerp(oldDirection, aroundDirection / around.a, kShare);
    }
    g_Light[texel] = float4(lerp(oldLight, mean, blend) * weight, weight);
    g_Direction[texel] = float4(lerp(oldDirection, direction, blend) * weight, visits);
}
