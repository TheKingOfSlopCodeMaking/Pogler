// Decides on the GPU which chunk meshes are drawn (Engine/Renderer/ChunkCuller.h).
//
// CSFirst lists what was visible in the last frame; that is drawn into the depth buffer. CSPyramid
// reduces this depth to a pyramid of the farthest depths, and CSSecond tests the box of every mesh
// against it: what is hidden behind other things is left out, what has come into view since the last
// frame is added. So nothing visible is ever missing, however fast things change.

#define CULL_ROOT_SIGNATURE \
    "CBV(b0), " \
    "RootConstants(num32BitConstants = 8, b1), " \
    "SRV(t0), " \
    "SRV(t1), " \
    "DescriptorTable(SRV(t2)), " \
    "UAV(u0), " \
    "UAV(u1), " \
    "UAV(u2), " \
    "UAV(u3), " \
    "UAV(u4)"

cbuffer CullConstants : register(b0)
{
    float4x4 g_ViewProjection; // camera-relative, row-vector convention
    float    g_VoxelSize;
    uint     g_MeshCount;
    uint     g_MaxCommands;
    uint     g_LevelCount;
    float2   g_ScreenSize;
    float2   g_Padding;
    uint4    g_Levels[14];     // of the pyramid: offset, width, height; the first is half the screen
};

cbuffer PyramidConstants : register(b1)
{
    uint4 g_Source; // offset, width, height; w = 1: read the depth buffer
    uint4 g_Target;
};

struct MeshRecord // matches ChunkRenderer::MeshRecord
{
    uint2 vertices; // GPU address
    uint  vertexBytes;
    uint  object;
    int3  origin;   // of the chunk within its object, voxels
    uint  boundsMin; // 8 bits per axis
    uint  boundsMax;
    uint  faceStart[7];
};

struct ObjectGpu // matches ChunkRenderer::ObjectGpu
{
    float4 rows[3];     // rotation and camera-relative position, meters
    int3   colorOrigin;
    uint   placed;
    int3   anchor;      // subtracted from the mesh origins, so that they stay exact far from (0, 0, 0)
    uint   padding;
};

StructuredBuffer<MeshRecord> g_Meshes  : register(t0);
StructuredBuffer<ObjectGpu>  g_Objects : register(t1);
Texture2D<float>             g_Depth   : register(t2);

RWStructuredBuffer<uint>  g_Visible   : register(u0); // per mesh: visible in the last frame
RWStructuredBuffer<float> g_Pyramid   : register(u1);
RWByteAddressBuffer       g_Counts    : register(u2);
RWByteAddressBuffer       g_CommandsA : register(u3);
RWByteAddressBuffer       g_CommandsB : register(u4);

// Byte offsets in g_Counts; match ChunkCuller.cpp.
static const uint kCountFirst = 0, kCountAll = 4, kCountRest = 8;
static const uint kStatDrawn = 12, kStatHidden = 16, kStatOutside = 20, kStatTriangles = 24;

static const uint kCommandBytes = 104; // ChunkRenderer::DrawCommand
static const uint kSmallGap = 24;      // drawing a few hidden quads is cheaper than another command

struct Placed
{
    float3x3 rotation;
    float3 translation;
    float3 lo, hi; // bounds in voxels
    int3 colorOrigin;
};

uint3 Unpack(uint v) { return uint3(v & 255u, (v >> 8) & 255u, (v >> 16) & 255u); }

bool Place(MeshRecord mesh, out Placed p)
{
    p = (Placed)0;
    const ObjectGpu object = g_Objects[mesh.object];
    if (object.placed == 0)
    {
        return false;
    }
    p.rotation = float3x3(object.rows[0].xyz, object.rows[1].xyz, object.rows[2].xyz);
    p.translation = mul(p.rotation, float3(mesh.origin - object.anchor) * g_VoxelSize) +
                    float3(object.rows[0].w, object.rows[1].w, object.rows[2].w);
    p.lo = float3(Unpack(mesh.boundsMin));
    p.hi = float3(Unpack(mesh.boundsMax));
    p.colorOrigin = object.colorOrigin + mesh.origin;
    return true;
}

struct OnScreen
{
    bool inside;    // the view
    bool crossing;  // the camera's plane: always drawn
    float nearest;  // depth (reversed: larger is nearer)
    float2 lo, hi;  // pixels
};

OnScreen Project(Placed p)
{
    OnScreen s;
    s.crossing = false;
    s.nearest = 0.0;
    s.lo = 1e9;
    s.hi = -1e9;
    uint outside = 63;
    for (uint i = 0; i < 8; ++i)
    {
        const float3 corner = float3((i & 1) ? p.hi.x : p.lo.x, (i & 2) ? p.hi.y : p.lo.y, (i & 4) ? p.hi.z : p.lo.z);
        const float4 c = mul(float4(mul(p.rotation, corner * g_VoxelSize) + p.translation, 1.0), g_ViewProjection);
        outside &= (c.x < -c.w ? 1u : 0u) | (c.x > c.w ? 2u : 0u) | (c.y < -c.w ? 4u : 0u) | (c.y > c.w ? 8u : 0u) |
                   (c.z > c.w ? 16u : 0u) | (c.z < 0.0 ? 32u : 0u);
        if (c.w < 0.02)
        {
            s.crossing = true;
            continue;
        }
        const float3 ndc = c.xyz / c.w;
        const float2 pixel = float2(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5) * g_ScreenSize;
        s.lo = min(s.lo, pixel);
        s.hi = max(s.hi, pixel);
        s.nearest = max(s.nearest, ndc.z);
    }
    s.inside = outside == 0;
    return s;
}

bool Hidden(OnScreen s)
{
    if (s.crossing)
    {
        return false;
    }
    const uint2 last = uint2(g_ScreenSize) - 1;
    const uint2 lo = min(uint2(max(s.lo - 0.5, 0.0)), last);
    const uint2 hi = min(uint2(max(s.hi + 0.5, 0.0)), last);
    uint level = 1;
    while (level < g_LevelCount && any((hi >> level) - (lo >> level) > 3))
    {
        ++level;
    }
    const uint4 l = g_Levels[level - 1];
    const uint2 a = lo >> level, b = hi >> level;
    const float nearest = s.nearest * 1.0001; // against rounding: nothing hides itself
    for (uint y = a.y; y <= b.y; ++y)
    {
        for (uint x = a.x; x <= b.x; ++x)
        {
            if (nearest >= g_Pyramid[l.x + y * l.y + x])
            {
                return false;
            }
        }
    }
    return true;
}

// The parts of the mesh whose faces can look at the camera: up to three runs of quads.
uint FindRanges(MeshRecord mesh, Placed p, out uint2 ranges[3])
{
    ranges[0] = ranges[1] = ranges[2] = 0;
    const float3 eye = -mul(p.translation, p.rotation) / g_VoxelSize; // the camera in the mesh, voxels
    uint count = 0;
    for (uint f = 0; f < 6; ++f)
    {
        const uint axis = f >> 1;
        const bool shown = (f & 1) ? eye[axis] < p.hi[axis] + 0.5 : eye[axis] > p.lo[axis] - 0.5;
        const uint first = mesh.faceStart[f], end = mesh.faceStart[f + 1];
        if (!shown || first == end)
        {
            continue;
        }
        if (count > 0 && first - ranges[count - 1].y <= kSmallGap)
        {
            ranges[count - 1].y = end;
        }
        else if (count < 3)
        {
            ranges[count++] = uint2(first, end);
        }
        else
        {
            ranges[2].y = end; // cannot happen: opposite faces are never both apart
        }
    }
    return count;
}

void Write(RWByteAddressBuffer target, uint index, MeshRecord mesh, Placed p, uint2 range)
{
    if (index >= g_MaxCommands)
    {
        return;
    }
    const uint at = index * kCommandBytes;
    target.Store4(at, uint4(mesh.vertices, mesh.vertexBytes, 8));
    target.Store4(at + 16, asuint(float4(p.rotation[0], p.translation.x)));
    target.Store4(at + 32, asuint(float4(p.rotation[1], p.translation.y)));
    target.Store4(at + 48, asuint(float4(p.rotation[2], p.translation.z)));
    target.Store4(at + 64, uint4(asuint(p.colorOrigin), 0));
    target.Store4(at + 80, uint4((range.y - range.x) * 6, 1, range.x * 6, 0));
    target.Store2(at + 96, uint2(0, 0));
}

[RootSignature(CULL_ROOT_SIGNATURE)]
[numthreads(64, 1, 1)]
void CSFirst(uint id : SV_DispatchThreadID)
{
    if (id >= g_MeshCount || g_Visible[id] == 0)
    {
        return;
    }
    const MeshRecord mesh = g_Meshes[id];
    Placed p;
    if (!Place(mesh, p) || !Project(p).inside)
    {
        return;
    }
    uint2 ranges[3];
    const uint count = FindRanges(mesh, p, ranges);
    uint at = 0;
    if (count > 0)
    {
        g_Counts.InterlockedAdd(kCountFirst, count, at);
    }
    for (uint i = 0; i < count; ++i)
    {
        Write(g_CommandsA, at + i, mesh, p, ranges[i]);
    }
}

[RootSignature(CULL_ROOT_SIGNATURE)]
[numthreads(64, 1, 1)]
void CSSecond(uint id : SV_DispatchThreadID)
{
    if (id >= g_MeshCount)
    {
        return;
    }
    const uint before = g_Visible[id];
    uint now = 0;
    const MeshRecord mesh = g_Meshes[id];
    Placed p;
    if (Place(mesh, p))
    {
        const OnScreen s = Project(p);
        now = s.inside && !Hidden(s) ? 1 : 0;
        g_Counts.InterlockedAdd(now ? kStatDrawn : s.inside ? kStatHidden : kStatOutside, 1);
    }
    if (now != before)
    {
        g_Visible[id] = now;
    }
    if (now == 0)
    {
        return;
    }
    uint2 ranges[3];
    const uint count = FindRanges(mesh, p, ranges);
    if (count == 0)
    {
        return;
    }
    uint at = 0, atRest = 0, quads = 0;
    g_Counts.InterlockedAdd(kCountAll, count, at);
    if (before == 0)
    {
        g_Counts.InterlockedAdd(kCountRest, count, atRest);
    }
    for (uint i = 0; i < count; ++i)
    {
        Write(g_CommandsA, at + i, mesh, p, ranges[i]);
        if (before == 0)
        {
            Write(g_CommandsB, atRest + i, mesh, p, ranges[i]);
        }
        quads += ranges[i].y - ranges[i].x;
    }
    g_Counts.InterlockedAdd(kStatTriangles, quads * 2);
}

float ReadSource(uint2 at)
{
    at = min(at, g_Source.yz - 1);
    return g_Source.w ? g_Depth.Load(int3(at, 0)) : g_Pyramid[g_Source.x + at.y * g_Source.y + at.x];
}

[RootSignature(CULL_ROOT_SIGNATURE)]
[numthreads(8, 8, 1)]
void CSPyramid(uint2 id : SV_DispatchThreadID)
{
    if (any(id >= g_Target.yz))
    {
        return;
    }
    const uint2 s = id * 2;
    g_Pyramid[g_Target.x + id.y * g_Target.y + id.x] =
        min(min(ReadSource(s), ReadSource(s + uint2(1, 0))), min(ReadSource(s + uint2(0, 1)), ReadSource(s + uint2(1, 1))));
}
