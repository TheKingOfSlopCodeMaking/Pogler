// VoxelMotion.hlsl - how far things that move by themselves (debris, the character, the car, rubble) moved on
// the screen since the last frame, for DLSS. Drawn over the velocity of the still world (PSVelocity in
// Post.hlsl), against the depth the prepass left. Same vertices as VoxelChunk.hlsl.

#include "Grain.hlsli"

#define VOXEL_MOTION_ROOT_SIGNATURE \
    "RootFlags(ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT), " \
    "CBV(b0), " \
    "RootConstants(num32BitConstants = 24, b1)"

cbuffer MotionFrame : register(b0)
{
    float4x4 g_ViewProjection;             // jittered, like the depth
    float4x4 g_ViewProjectionNoJitter;
    float4x4 g_PrevViewProjectionNoJitter; // relative to the camera's last position
    float2   g_HalfSize;                   // of the picture, pixels
    float    g_VoxelSize;
    float    g_Padding;
};

cbuffer MotionObject : register(b1)
{
    // Rows (R | T) of the transform from mesh-local meters to camera-relative ones, now and in the last frame.
    // For rubble: the camera in voxels and the blend between the poses, now in g_Now[0] and then in g_Before[0].
    float4 g_Now[3];
    float4 g_Before[3];
};

struct VSOutput
{
    float4 position : SV_Position;
    float3 now      : TEXCOORD0; // clip space x, y, w without jitter
    float3 before   : TEXCOORD1;
};

VSOutput Project(float3 now, float3 before)
{
    VSOutput output;
    output.position = mul(float4(now, 1.0), g_ViewProjection);
    output.now = mul(float4(now, 1.0), g_ViewProjectionNoJitter).xyw;
    output.before = mul(float4(before, 1.0), g_PrevViewProjectionNoJitter).xyw;
    return output;
}

[RootSignature(VOXEL_MOTION_ROOT_SIGNATURE)]
VSOutput VSMotion(uint packed : POSITION)
{
    const float4 p = float4(float3(packed & 63u, (packed >> 6) & 63u, (packed >> 12) & 63u) * g_VoxelSize, 1.0);
    return Project(float3(dot(g_Now[0], p), dot(g_Now[1], p), dot(g_Now[2], p)),
                   float3(dot(g_Before[0], p), dot(g_Before[1], p), dot(g_Before[2], p)));
}

[RootSignature(VOXEL_MOTION_ROOT_SIGNATURE)]
VSOutput VSGrainMotion(GrainInput input)
{
    const float3 unit = GrainCorner(input.vertex);
    const float now = g_Now[0].w, before = g_Before[0].w;
    return Project(GrainPoint(input, unit, GrainRotation(input, now), now, g_Now[0].xyz) * g_VoxelSize,
                   GrainPoint(input, unit, GrainRotation(input, before), before, g_Before[0].xyz) * g_VoxelSize);
}

float2 PSMotion(VSOutput input) : SV_Target
{
    return (input.before.xy / input.before.z - input.now.xy / input.now.z) * float2(1.0, -1.0) * g_HalfSize;
}
