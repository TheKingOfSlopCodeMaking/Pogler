// Image.hlsl - a picture or a video on the screen (the main menu): one quad, generated from SV_VertexID.
// Drawn into a view without sRGB conversion, so the colors arrive exactly as they are in the file.
// Colors are premultiplied with alpha.

#define IMAGE_ROOT_SIGNATURE \
    "RootConstants(num32BitConstants = 16, b0)," \
    "DescriptorTable(SRV(t0), visibility = SHADER_VISIBILITY_PIXEL)," \
    "StaticSampler(s0, filter = FILTER_MIN_MAG_MIP_LINEAR, addressU = TEXTURE_ADDRESS_CLAMP," \
    "              addressV = TEXTURE_ADDRESS_CLAMP, visibility = SHADER_VISIBILITY_PIXEL)"

#define VIDEO_ROOT_SIGNATURE \
    "RootConstants(num32BitConstants = 16, b0)," \
    "DescriptorTable(SRV(t0, numDescriptors = 2), visibility = SHADER_VISIBILITY_PIXEL)," \
    "StaticSampler(s0, filter = FILTER_MIN_MAG_MIP_LINEAR, addressU = TEXTURE_ADDRESS_CLAMP," \
    "              addressV = TEXTURE_ADDRESS_CLAMP, visibility = SHADER_VISIBILITY_PIXEL)"

cbuffer ImageConstants : register(b0)
{
    float4 g_Rect; // left, top, right, bottom in clip space
    float4 g_Tint; // multiplies the color
    // Video only (VideoColors in ImagePass.h).
    float4 g_FromColor;      // red from Cr, green from Cb and Cr, blue from Cb
    float2 g_FromBrightness; // offset, scale
    float2 g_Unused;
};

Texture2D<float4> g_Image : register(t0); // a video's brightness in red
Texture2D<float2> g_Color : register(t1); // and its color, at half the size: Cb, Cr
SamplerState g_Sampler : register(s0);

struct VSOutput
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

[RootSignature(IMAGE_ROOT_SIGNATURE)]
VSOutput VSMain(uint vertexId : SV_VertexID)
{
    VSOutput o;
    o.uv = float2(vertexId & 1, vertexId >> 1); // a strip of four
    o.position = float4(lerp(g_Rect.xy, g_Rect.zw, o.uv), 0.0, 1.0);
    return o;
}

float4 PSMain(VSOutput input) : SV_Target
{
    return g_Image.Sample(g_Sampler, input.uv) * g_Tint;
}

[RootSignature(VIDEO_ROOT_SIGNATURE)]
float4 PSVideo(VSOutput input) : SV_Target
{
    const float y = (g_Image.Sample(g_Sampler, input.uv).r - g_FromBrightness.x) * g_FromBrightness.y;
    const float2 c = g_Color.Sample(g_Sampler, input.uv) - 128.0 / 255.0;
    const float3 rgb = y + float3(g_FromColor.x * c.y, g_FromColor.y * c.x + g_FromColor.z * c.y, g_FromColor.w * c.x);
    return float4(saturate(rgb) * g_Tint.rgb, 1.0);
}
