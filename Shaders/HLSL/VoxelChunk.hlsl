// VoxelChunk.hlsl - renders greedy-meshed voxel chunks.
//
// Vertex format (8 bytes, see Engine/Voxel/ChunkMesher.h):
//   position:   x 0-5 | y 6-11 | z 12-17 (chunk-local voxel corner) | face 18-20
//   attributes: material id 0-15 | ambient occlusion of this corner 16-17 (0 dark .. 3 open)
// Positions are camera-relative: each draw supplies the chunk origin minus the camera
// position (computed on the CPU), and g_ViewProjection has the camera at the origin.
//
// Conventions: left-handed, +Y up, reversed-Z (GREATER), linear color into an sRGB target.

#include "Lighting.hlsli"

#define VOXEL_CHUNK_ROOT_SIGNATURE \
    "RootFlags(ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT), " \
    "CBV(b0), " \
    "SRV(t0), " \
    "RootConstants(num32BitConstants = 16, b1), " \
    "DescriptorTable(SRV(t1)), " \
    "DescriptorTable(SRV(t2)), " \
    "SRV(t3), " \
    "DescriptorTable(SRV(t4, numDescriptors = 2)), " \
    "SRV(t6), " \
    "DescriptorTable(SRV(t0, space = 1, numDescriptors = 64, flags = DESCRIPTORS_VOLATILE)), " \
    "SRV(t7), " \
    "DescriptorTable(SRV(t8, numDescriptors = 2)), " \
    "DescriptorTable(SRV(t10)), " \
    "StaticSampler(s1, filter = FILTER_MIN_MAG_LINEAR_MIP_POINT), " \
    "StaticSampler(s0, filter = FILTER_COMPARISON_MIN_MAG_LINEAR_MIP_POINT, " \
    "addressU = TEXTURE_ADDRESS_BORDER, addressV = TEXTURE_ADDRESS_BORDER, addressW = TEXTURE_ADDRESS_BORDER, " \
    "comparisonFunc = COMPARISON_LESS_EQUAL, borderColor = STATIC_BORDER_COLOR_OPAQUE_WHITE)"

cbuffer FrameConstants : register(b0)
{
    float4x4 g_ViewProjection; // camera-relative, row-vector convention
    float3   g_SunDirection;   // direction light travels, normalized
    float    g_Time;
    float3   g_SkyColor;       // linear; also the fog color
    float    g_FogDensity;     // per meter
    float    g_VoxelSize;      // meters
    float    g_SunIntensity;   // HDR sun brightness
    float2   g_FramePadding;
    float4x4 g_ShadowMatrix;   // camera-relative position -> sun shadow clip space
    float    g_ShadowTexel;    // one shadow-map texel in UV units
    float    g_FrameIndex;     // varies per-pixel noise every frame
    float2   g_ShadowPadding;
    float3   g_CameraTexel;    // light volume: the camera in cells, modulo the volume size
    float    g_IndirectLight;  // 1 = the light volume is available
    float3   g_LightWindowMin; // camera-relative start of the volume, meters
    float    g_LightPadding;
    float3   g_ZenithColor;    // linear
    float    g_LightPadding2;
    float3   g_SunColor;       // linear
    float    g_LightPadding3;
    float3   g_CameraFromAnchor; // ray tracing scenes are placed relative to an anchor
    float    g_AnchorPadding;
    float4   g_FlashPosition[4]; // short-lived lights: camera-relative, w = 1 / radius
    float4   g_FlashColor[4];    // black = none
    float3   g_FarCameraTexel;    // the same for the coarse light volume
    float    g_FramePadding7;
    float3   g_FarLightWindowMin;
    float    g_FramePadding8;
    // Camera-relative position of what a pixel shows = viewDepth * (g_RayCorner + pixel.x * g_RayX + pixel.y * g_RayY).
    float3   g_RayCorner;
    float    g_FramePadding9;
    float3   g_RayX;
    float    g_FramePadding10;
    float3   g_RayY;
    float    g_FramePadding11;
};

Texture2D<float>       g_ShadowMap     : register(t1);
SamplerComparisonState g_ShadowSampler : register(s0);
Texture2D<float>       g_Ssao          : register(t2); // screen-space AO, 1 = open
Texture2D<float>       g_Depth         : register(t10); // of the depth prepass (main pass only)
Texture3D<float4>      g_Light          : register(t4); // see LightVolume.hlsl
Texture3D<float4>      g_LightDirection : register(t5);
Texture3D<float4>      g_FarLight          : register(t8);
Texture3D<float4>      g_FarLightDirection : register(t9);
SamplerState           g_WrapSampler    : register(s1);

cbuffer ChunkConstants : register(b1)
{
    // Mesh-local meters -> camera-relative world meters: world = R * p + T, rows (R | T).
    // Identity rotation for world chunks; the physics pose for moving debris.
    float4 g_Row0;
    float4 g_Row1;
    float4 g_Row2;
    int3   g_ChunkOriginVoxels; // world voxel coordinate of the mesh origin (color variation)
    int    g_ChunkPadding;
};

float3 TransformPoint(float3 p)
{
    return float3(dot(g_Row0.xyz, p) + g_Row0.w, dot(g_Row1.xyz, p) + g_Row1.w, dot(g_Row2.xyz, p) + g_Row2.w);
}

float3 TransformDirection(float3 d)
{
    return float3(dot(g_Row0.xyz, d), dot(g_Row1.xyz, d), dot(g_Row2.xyz, d));
}

struct MaterialGpu
{
    float3 baseColor; // linear
    float  emissive;  // light given off, times baseColor
    float  gloss;     // 0 matt .. 1 mirror
    float  grain;     // brightness variation from voxel to voxel
    float  metal;     // 1 = reflections take on the base color
    float  padding;
};
StructuredBuffer<MaterialGpu> g_Materials : register(t0);

// Order matches nova::voxel::Face.
static const float3 kFaceNormal[6] = {
    float3( 1, 0, 0), float3(-1, 0, 0),
    float3( 0, 1, 0), float3( 0,-1, 0),
    float3( 0, 0, 1), float3( 0, 0,-1)
};

struct VSInput
{
    uint position   : POSITION;
    uint attributes : MATERIAL;
};

struct VSOutput
{
    float4 position              : SV_Position;
    float3 localPosition         : TEXCOORD0; // chunk-local, in voxels
    float  viewDepth             : TEXCOORD1;
    nointerpolation uint face    : TEXCOORD2;
    nointerpolation float3 worldNormal : NORMAL;
    nointerpolation uint material : TEXCOORD3;
    float  ao                    : TEXCOORD4; // 0 = fully occluded corner, 1 = open
    float3 relPosition           : TEXCOORD5; // camera-relative world position, meters
};

[RootSignature(VOXEL_CHUNK_ROOT_SIGNATURE)]
VSOutput VSMain(VSInput input)
{
    const float3 local = float3(input.position & 63u, (input.position >> 6) & 63u, (input.position >> 12) & 63u);

    VSOutput output;
    output.relPosition   = TransformPoint(local * g_VoxelSize);
    output.position      = mul(float4(output.relPosition, 1.0), g_ViewProjection);
    output.localPosition = local;
    output.viewDepth     = output.position.w; // view-space depth for this projection
    output.face          = (input.position >> 18) & 7u;
    output.worldNormal   = TransformDirection(kFaceNormal[output.face]);
    output.material      = input.attributes & 0xFFFFu;
    output.ao            = float((input.attributes >> 16) & 3u) / 3.0;
    return output;
}

// One box of rubble per instance (Engine/Renderer/RubbleInstance.h). ChunkConstants holds, instead of a
// transform: g_Row0 = camera (voxels) and how far to blend from the previous to the present pose.
struct GrainInput
{
    float3 previous         : PREVIOUS; // center, voxels
    float3 position         : POSITION;
    float4 previousRotation : PREVROTATION;
    float4 rotation         : ROTATION;
    int4   origin           : ORIGIN; // for the color; w = material
    uint4  size             : SIZE;   // voxels; w = drawn smaller by that many 255ths
    uint   vertex           : SV_VertexID;
};

[RootSignature(VOXEL_CHUNK_ROOT_SIGNATURE)]
VSOutput VSGrain(GrainInput input)
{
    // Four corners per face, wound like the quads of a chunk.
    static const uint2 kCorner[4] = {uint2(0, 0), uint2(1, 0), uint2(1, 1), uint2(0, 1)};
    const uint face = input.vertex >> 2;
    const uint axis = face >> 1;
    const bool negative = (face & 1) != 0;
    const uint corner = input.vertex & 3;
    const uint2 c = kCorner[negative ? 3 - corner : corner];
    float3 unit = 0.0;
    unit[axis] = negative ? 0.0 : 1.0;
    unit[(axis + 1) % 3] = c.x;
    unit[(axis + 2) % 3] = c.y;

    const float blend = g_Row0.w;
    const float4 from = dot(input.previousRotation, input.rotation) < 0.0 ? -input.previousRotation : input.previousRotation;
    const float4 q = normalize(lerp(from, input.rotation, blend));
    const float3 size = float3(input.size.xyz);
    float3 p = (unit - 0.5) * size * (1.0 - float(input.size.w) / 255.0);
    p += 2.0 * cross(q.xyz, cross(q.xyz, p) + q.w * p);
    const float3 n = kFaceNormal[face];

    VSOutput output;
    output.relPosition   = (lerp(input.previous, input.position, blend) - g_Row0.xyz + p) * g_VoxelSize;
    output.position      = mul(float4(output.relPosition, 1.0), g_ViewProjection);
    output.localPosition = unit * size + float3(input.origin.xyz);
    output.viewDepth     = output.position.w;
    output.face          = face;
    output.worldNormal   = n + 2.0 * cross(q.xyz, cross(q.xyz, n) + q.w * n);
    output.material      = uint(input.origin.w) & 0xFFFFu;
    output.ao            = 1.0;
    return output;
}

float Hash31(float3 p)
{
    p = frac(p * float3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return frac((p.x + p.y) * p.z);
}

// Fraction of sunlight reaching a point (1 = lit). The point is pushed out along the face normal
// by most of a voxel first (normal-offset bias), then a 3x3 percentage-closer filter softens the
// shadow edge. Outside the shadow map everything is lit.
float SunVisibility(float3 relPosition, float3 normal)
{
    const float4 s  = mul(float4(relPosition + normal * (g_VoxelSize * 0.75), 1.0), g_ShadowMatrix);
    const float2 uv = s.xy * float2(0.5, -0.5) + 0.5;
    if (any(uv < 0.0) || any(uv > 1.0) || s.z >= 1.0)
    {
        return 1.0;
    }
    float lit = 0.0;
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            lit += g_ShadowMap.SampleCmpLevelZero(g_ShadowSampler, uv + float2(x, y) * g_ShadowTexel, s.z - 0.0002);
        }
    }
    return lit / 9.0;
}

// How much a volume counts at a point: 1 inside, fading to 0 over `fade` meters towards its end.
float InVolume(float3 relPosition, float3 windowMin, float3 size, float margin, float fade)
{
    const float3 inWindow = relPosition - windowMin;
    const float3 edge = min(inWindow, size - inWindow);
    return smoothstep(0.0, 1.0, (min(edge.x, min(edge.y, edge.z)) - margin) / fade);
}

float3 FarLight(float3 relPosition, float3 n, float3 plain)
{
    const float3 size = float3(kFarLightCells) * kFarLightCellMeters;
    const float inside = InVolume(relPosition, g_FarLightWindowMin, size, 0.8, 4.0);
    if (inside == 0.0)
    {
        return plain;
    }
    const float3 uvw = ((relPosition + n * kFarLightCellMeters) / kFarLightCellMeters + g_FarCameraTexel) / float3(kFarLightCells);
    const float4 light = g_FarLight.SampleLevel(g_WrapSampler, uvw, 0);
    if (light.a < 1e-2)
    {
        return plain;
    }
    const float3 direction = g_FarLightDirection.SampleLevel(g_WrapSampler, uvw, 0).xyz / light.a;
    return lerp(plain, LightTowards(light.rgb / light.a, direction, n), inside);
}

// Light from everywhere but the sun at a camera-relative point facing n: the light volumes where they
// reach, else a constant sky from above and a dim warm bounce from below.
float3 IndirectLight(float3 relPosition, float3 n)
{
    float3 plain = lerp(float3(0.13, 0.11, 0.08) * dot(g_SkyColor, 0.52), g_SkyColor * 0.6, n.y * 0.5 + 0.5);
    if (g_IndirectLight == 0.0)
    {
        return plain;
    }
    const float3 size = float3(kLightCells) * kLightCellMeters;
    const float inside = InVolume(relPosition, g_LightWindowMin, size, 0.2, 3.0);
    if (inside < 1.0)
    {
        plain = FarLight(relPosition, n, plain);
    }
    if (inside == 0.0)
    {
        return plain;
    }
    // One cell off the surface: the cells in the wall must not be mixed in.
    const float3 uvw = ((relPosition + n * kLightCellMeters) / kLightCellMeters + g_CameraTexel) / float3(kLightCells);
    const float4 light = g_Light.SampleLevel(g_WrapSampler, uvw, 0);
    if (light.a < 1e-2)
    {
        // Only the air next to surfaces is traced. Things in the open (a person, falling debris) take
        // the light from the ground below them and from what is in front of the surface.
        static const float3 kSteps[7] = {float3(0.0, 0.3, 0.3), float3(0.0, 0.6, 0.6), float3(0.0, 1.0, 1.0), float3(0.0, 1.5, 1.5),
                                         float3(0.5, 0.0, 0.8), float3(1.0, 0.0, 1.2), float3(1.8, 0.0, 2.0)}; // along n, down, distance
        float4 found = 0.0;
        float3 foundDirection = 0.0;
        [loop] for (int i = 0; i < 7; ++i)
        {
            const float3 at = uvw + (n * kSteps[i].x - float3(0.0, kSteps[i].y, 0.0)) / size;
            const float weight = 1.0 / (0.2 + kSteps[i].z * kSteps[i].z);
            found += g_Light.SampleLevel(g_WrapSampler, at, 0) * weight;
            foundDirection += g_LightDirection.SampleLevel(g_WrapSampler, at, 0).xyz * weight;
        }
        if (found.a < 1e-3)
        {
            return plain;
        }
        return lerp(plain, max(LightTowards(found.rgb / found.a, foundDirection / found.a, n), plain * 0.6), inside);
    }
    const float3 direction = g_LightDirection.SampleLevel(g_WrapSampler, uvw, 0).xyz / light.a;
    return lerp(plain, LightTowards(light.rgb / light.a, direction, n), inside);
}

// `footprint`: how many voxels one pixel spans. Where several voxels share a pixel, showing the shade of
// just one of them makes the picture flicker: patches some pixels wide take over there.
float3 VoxelColor(MaterialGpu material, float3 cell, float footprint)
{
    const float seen = 1.0 - smoothstep(0.4, 1.2, footprint);
    float shade = 2.0 * Hash31(cell) - 1.0;
    if (seen < 1.0)
    {
        const float level = max(log2(footprint * 5.0), 0.0);
        const float size = exp2(floor(level));
        const float patches = lerp(Hash31(floor(cell / size)), Hash31(floor(cell / (size * 2.0))), frac(level));
        shade = lerp((2.0 * patches - 1.0) * 0.6, shade, seen);
    }
    return material.baseColor * (1.0 + material.grain * shade);
}

// The slope of the surface around a pixel, across the steps of its voxels. A slope made of cubes smaller
// than a pixel shows now the bright top of a step, now its dark side; together they are as bright as the
// slope itself would be. `depth` is that of the pixel in g_Depth, `faceNormal` the result if there is no
// surface to speak of.
float3 SlopeNormal(float2 pixel, float depth, float viewDepth, float3 faceNormal)
{
    // Depth is linear on the screen across a plane. Its gradient, by least squares over pairs of
    // opposite pixels; a pair counts little if the pixel is not halfway between the two.
    static const int2 kPairs[12] = {int2(2, 1), int2(-1, 2), int2(4, -2), int2(2, 4), int2(6, 1), int2(-1, 6),
                                    int2(5, 5), int2(5, -5), int2(9, 3), int2(-3, 9), int2(8, -6), int2(6, 8)};
    float xx = 0.0, xy = 0.0, yy = 0.0, x = 0.0, y = 0.0;
    // At the rim of the picture: the slope a few pixels further in.
    uint2 size2;
    g_Depth.GetDimensions(size2.x, size2.y);
    const int2 center = clamp(int2(pixel), 10, int2(size2) - 11);
    if (any(center != int2(pixel)))
    {
        const float inner = g_Depth.Load(int3(center, 0));
        depth = inner > 0.0 ? inner : depth;
    }
    [unroll] for (int i = 0; i < 12; ++i)
    {
        const float2 o = float2(kPairs[i]);
        const float a = g_Depth.Load(int3(center + kPairs[i], 0));
        const float b = g_Depth.Load(int3(center - kPairs[i], 0));
        const float rise = 0.5 * (a - b);
        const float bent = (a + b - 2.0 * depth) / (depth * 0.008 + abs(rise) * 0.3);
        const float w = exp(-bent * bent) + 1e-5;
        xx += w * o.x * o.x;
        xy += w * o.x * o.y;
        yy += w * o.y * o.y;
        x += w * o.x * rise;
        y += w * o.y * rise;
    }
    const float determinant = max(xx * yy - xy * xy, 1e-12);
    const float2 gradient = float2(yy * x - xy * y, xx * y - xy * x) / determinant / depth; // relative

    const float3 ray = g_RayCorner + pixel.x * g_RayX + pixel.y * g_RayY;
    const float3 alongX = (ray + g_RayX) / max(1.0 + gradient.x, 0.05) - ray;
    const float3 alongY = (ray + g_RayY) / max(1.0 + gradient.y, 0.05) - ray;
    float3 n = cross(alongX, alongY);
    const float size = length(n);
    if (!(size > 1e-20))
    {
        return faceNormal;
    }
    n /= size;
    return dot(n, ray) > 0.0 ? -n : n;
}

#if NOVA_RAYTRACING
// Ray-traced sun shadows (DXR inline ray tracing, Shader Model 6.5). Built with
// -D NOVA_RAYTRACING=1 into VoxelChunkRT.ps; used when the device supports DXR 1.1.
RaytracingAccelerationStructure g_Scene       : register(t3); // the world's chunks
RaytracingAccelerationStructure g_MovingScene : register(t7); // debris, boat, character

float InterleavedGradientNoise(float2 pixel)
{
    pixel += g_FrameIndex * 5.588238;
    return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

// One shadow ray towards a random point of the sun's disc (angular radius ~0.5 degrees, a bit
// wider than the real sun for visible penumbrae). Each pixel and frame picks another point, so
// the soft edge is noisy per frame and TAA turns it into a smooth penumbra.
float SunVisibilityRayTraced(float3 relPosition, float3 normal, float2 pixel)
{
    const float3 toSun = -g_SunDirection;
    const float3 t = normalize(cross(toSun, abs(toSun.y) < 0.99 ? float3(0, 1, 0) : float3(1, 0, 0)));
    const float3 b = cross(toSun, t);
    const float angle = InterleavedGradientNoise(pixel) * 6.2831853;
    const float radius = sqrt(InterleavedGradientNoise(pixel.yx + 17.0)) * 0.009;
    const float3 dir = normalize(toSun + (t * cos(angle) + b * sin(angle)) * radius);

    RayDesc ray;
    ray.Origin = relPosition + g_CameraFromAnchor + normal * (g_VoxelSize * 0.05); // off the face, against self-hits
    ray.Direction = dir;
    ray.TMin = 0.0;
    ray.TMax = 150.0;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    query.TraceRayInline(g_Scene, RAY_FLAG_NONE, 0xFF, ray);
    query.Proceed(); // all geometry is opaque: one call finds the first hit, if any
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        return 0.0;
    }
    query.TraceRayInline(g_MovingScene, RAY_FLAG_NONE, 0xFF, ray);
    query.Proceed();
    return query.CommittedStatus() == COMMITTED_TRIANGLE_HIT ? 0.0 : 1.0;
}

// Mirror reflections: what a ray hits is looked up in the mesh pages and shaded with sun, indirect
// light and its own glow. Matches InstanceGpu in ChunkRenderer.cpp.
struct InstanceGpu
{
    uint page;       // index into g_MeshPages (0xFFFFFFFF = not available)
    uint byteOffset;
    uint quadCount;
    uint padding;
    int3 originVoxels;
    uint padding2;
};
StructuredBuffer<InstanceGpu> g_Instances : register(t6);
ByteAddressBuffer g_MeshPages[64] : register(t0, space1);

struct RayHit
{
    float t; // < 0: nothing hit
    uint instance;
    uint quad;
    float3x3 toWorld;
    float3 local; // hit point in the mesh, in voxels
};

void TraceClosest(RaytracingAccelerationStructure scene, inout RayDesc ray, inout RayHit hit)
{
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
    query.TraceRayInline(scene, RAY_FLAG_NONE, 0xFF, ray);
    query.Proceed();
    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        hit.t = query.CommittedRayT();
        hit.instance = query.CommittedInstanceID();
        hit.quad = query.CommittedPrimitiveIndex() / 2;
        hit.toWorld = (float3x3)query.CommittedObjectToWorld3x4();
        hit.local = query.CommittedObjectRayOrigin() + query.CommittedObjectRayDirection() * hit.t;
        ray.TMax = hit.t; // only something nearer can replace it
    }
}

float3 Reflection(float3 relPosition, float3 normal, float3 dir, float2 pixel)
{
    const float3 start = relPosition + normal * (g_VoxelSize * 0.05);
    RayDesc ray;
    ray.Origin = start + g_CameraFromAnchor;
    ray.Direction = dir;
    ray.TMin = 0.0;
    ray.TMax = 60.0;
    RayHit hit = (RayHit)0;
    hit.t = -1.0;
    TraceClosest(g_Scene, ray, hit);
    TraceClosest(g_MovingScene, ray, hit);
    if (hit.t < 0.0)
    {
        return SkyRadiance(dir, g_SkyColor, g_ZenithColor);
    }
    const float t = hit.t;
    const float3 position = start + dir * t;
    const InstanceGpu instance = g_Instances[hit.instance];
    const uint quad = hit.quad;
    float3 color = IndirectLight(position, -dir) * 0.4;
    if (instance.page < 64 && quad < instance.quadCount)
    {
        const uint2 v = g_MeshPages[NonUniformResourceIndex(instance.page)].Load2(instance.byteOffset + quad * 32);
        const float3 localNormal = kFaceNormal[min((v.x >> 18) & 7u, 5u)];
        const float3 n = normalize(mul(hit.toWorld, localNormal));
        const float3 local = hit.local;
        const MaterialGpu material = g_Materials[v.y & 0xFFFFu];
        const float3 albedo = VoxelColor(material, floor(local - localNormal * 0.5) + float3(instance.originVoxels), 0.0);
        float3 light = IndirectLight(position, n);
        const float sun = saturate(dot(n, -g_SunDirection)) * g_SunIntensity;
        if (sun > 0.0)
        {
            light += g_SunColor * sun * SunVisibilityRayTraced(position, n, pixel);
        }
        color = albedo * (light + material.emissive);
    }
    return lerp(color, g_SkyColor, 1.0 - exp(-g_FogDensity * t));
}
#endif

// Light of explosions and rocket motors, without shadows; faces turned away get a little (it is a ball
// of fire, not a point).
float3 FlashLight(float3 relPosition, float3 normal)
{
    float3 light = 0.0;
    for (uint i = 0; i < 4; ++i)
    {
        if (g_FlashColor[i].r <= 0.0)
            continue;
        const float3 to = g_FlashPosition[i].xyz - relPosition;
        const float d2 = dot(to, to);
        const float edge = saturate(1.0 - d2 * g_FlashPosition[i].w * g_FlashPosition[i].w);
        const float facing = saturate(dot(normal, to) / sqrt(d2 + 0.01) * 0.85 + 0.15);
        light += g_FlashColor[i].rgb * (facing * edge * edge / (1.0 + d2));
    }
    return light;
}

float4 PSMain(VSOutput input) : SV_Target
{
    const float3 n = kFaceNormal[input.face];

    // The voxel this pixel belongs to: step half a voxel back against the normal, so greedy
    // quads still show per-voxel variation.
    const float3 cell = floor(input.localPosition - n * 0.5) + float3(g_ChunkOriginVoxels);
    const MaterialGpu material = g_Materials[input.material];
    const float footprint = max(length(ddx(input.relPosition)), length(ddy(input.relPosition))) / g_VoxelSize;
    const float3 albedo = VoxelColor(material, cell, footprint);

    const float3 wn       = normalize(input.worldNormal);
    // Far away the steps of the voxels are too small for a pixel each: light them as the slope they form.
    const float  pixelSize = input.viewDepth * length(g_RayX);
    const float  blend    = smoothstep(0.3, 0.9, pixelSize / g_VoxelSize);
    float3 ln = wn;
    if (blend > 0.0)
    {
        ln = normalize(lerp(wn, SlopeNormal(input.position.xy, input.position.z, input.viewDepth, wn), blend) + wn * 1e-3);
    }
    const float  sun      = saturate(dot(ln, -g_SunDirection));
    // Corner occlusion darkens mostly the sky light; a little of it applies to the sun too.
    const float  ao       = lerp(input.ao * input.ao * (3.0 - 2.0 * input.ao), 0.9, blend); // smooth falloff
    const float3 above    = input.relPosition + ln * (pixelSize * 2.0 * blend); // over the steps next to it
#if NOVA_RAYTRACING
    const float  shadow   = sun > 0.0 ? SunVisibilityRayTraced(above, ln, input.position.xy) : 0.0;
#else
    const float  shadow   = sun > 0.0 ? SunVisibility(above, ln) : 0.0;
#endif
    const float3 sunLight = g_SunColor * g_SunIntensity * sun * shadow * lerp(0.8, 1.0, ao);
    const float  ssao     = g_Ssao.Load(int3(input.position.xy, 0));
    const float3 ambient  = IndirectLight(input.relPosition, ln) * lerp(0.3, 1.0, ao) * ssao;
    float3 lit = albedo * (sunLight + ambient + FlashLight(input.relPosition, ln) * ssao + material.emissive);

    if (material.gloss > 0.0)
    {
        const float3 view = normalize(input.relPosition);
        const float  fresnel = pow(1.0 - saturate(dot(wn, -view)), 5.0);
        const float  strength = material.gloss * lerp(lerp(0.12, 0.7, material.metal), 1.0, fresnel);
        float3 dir = reflect(view, wn);
#if NOVA_RAYTRACING
        // Less gloss: the ray strays more; TAA blurs the result.
        const float spread = (1.0 - material.gloss) * (1.0 - material.gloss) * 0.12;
        const float3 seed = float3(input.position.xy, fmod(g_FrameIndex, 64.0) * 7.0);
        const float3 random = float3(Hash31(seed), Hash31(seed + 113.0), Hash31(seed + 271.0)) * 2.0 - 1.0;
        dir = normalize(dir + random * spread);
        dir = dot(dir, wn) > 0.0 ? dir : reflect(dir, wn);
        const float3 seen = Reflection(input.relPosition, wn, dir, input.position.xy);
#else
        const float3 seen = IndirectLight(input.relPosition, dir);
#endif
        lit = lerp(lit, seen * lerp(1.0, material.baseColor, material.metal), strength);
    }

    const float fog = 1.0 - exp(-g_FogDensity * input.viewDepth);
    return float4(lerp(lit, g_SkyColor, saturate(fog)), 1.0);
}
