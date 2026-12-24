// Overlay.hlsl - screen-space crosshair (two thin quads), generated from SV_VertexID.
// Drawn last, without depth testing, alpha-blended.

#define OVERLAY_ROOT_SIGNATURE "RootConstants(num32BitConstants = 8, b0)"

cbuffer OverlayConstants : register(b0)
{
    float2 g_InvViewportSize; // 1 / pixels
    float  g_ArmLength;       // pixels from the center
    float  g_Thickness;       // pixels
    float4 g_Color;           // linear RGBA
};

// Two quads (12 vertices): horizontal bar, then vertical bar.
static const float2 kCorner[6] = {
    float2(-1, -1), float2(-1, 1), float2(1, 1),
    float2(-1, -1), float2(1, 1), float2(1, -1)
};

[RootSignature(OVERLAY_ROOT_SIGNATURE)]
float4 VSMain(uint vertexId : SV_VertexID) : SV_Position
{
    const uint bar = vertexId / 6;
    const float2 halfSize = bar == 0 ? float2(g_ArmLength, g_Thickness * 0.5) : float2(g_Thickness * 0.5, g_ArmLength);
    const float2 pixels = kCorner[vertexId % 6] * halfSize;
    return float4(pixels * 2.0 * g_InvViewportSize, 0.0, 1.0);
}

float4 PSMain() : SV_Target
{
    return g_Color;
}
