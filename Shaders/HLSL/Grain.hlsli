// Grain.hlsli - one box of rubble, fire or smoke per instance (Engine/Renderer/RubbleInstance.h): where its
// corners are at a moment between its two poses. Shared by the passes that draw them.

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

float3 Rotate(float4 q, float3 p)
{
    return p + 2.0 * cross(q.xyz, cross(q.xyz, p) + q.w * p);
}

// The corner of the unit cube a vertex stands for: four per face, wound like the quads of a chunk.
float3 GrainCorner(uint vertex)
{
    static const uint2 kCorner[4] = {uint2(0, 0), uint2(1, 0), uint2(1, 1), uint2(0, 1)};
    const uint axis = vertex >> 3;
    const bool negative = ((vertex >> 2) & 1) != 0;
    const uint corner = vertex & 3;
    const uint2 c = kCorner[negative ? 3 - corner : corner];
    float3 unit = 0.0;
    unit[axis] = negative ? 0.0 : 1.0;
    unit[(axis + 1) % 3] = c.x;
    unit[(axis + 2) % 3] = c.y;
    return unit;
}

// blend: 0 = the previous pose, 1 = the present one; less than 0 = before that, moving on the same way.
float4 GrainRotation(GrainInput input, float blend)
{
    const float4 from = dot(input.previousRotation, input.rotation) < 0.0 ? -input.previousRotation : input.previousRotation;
    return normalize(lerp(from, input.rotation, blend));
}

// Relative to `eye`, in voxels.
float3 GrainPoint(GrainInput input, float3 unit, float4 rotation, float blend, float3 eye)
{
    const float3 p = (unit - 0.5) * float3(input.size.xyz) * (1.0 - float(input.size.w) / 255.0);
    return lerp(input.previous, input.position, blend) - eye + Rotate(rotation, p);
}
