// Water.hlsl - transparent water surfaces (drawn after opaque voxels, no depth writes).
//
// Vertices: position in voxels relative to the tile (chunk column) + packed looks, see WaterMesher.h:
// smooth surfaces with normal, depth and foam; vertical sides; and droplets, which are drawn as
// soft round sprites facing the camera, so a stream of them reads as one jet. Deeper water is
// darker and less transparent. Everything is lit and fogged like the terrain.

#define WATER_ROOT_SIGNATURE \
    "RootFlags(ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT), " \
    "CBV(b0), " \
    "RootConstants(num32BitConstants = 8, b1)"

cbuffer FrameConstants : register(b0)
{
    float4x4 g_ViewProjection; // camera-relative
    float3   g_SunDirection;
    float    g_Time;
    float3   g_SkyColor;
    float    g_FogDensity;
    float    g_VoxelSize;
    float3   g_SunLight; // color * brightness
};

cbuffer WaterChunkConstants : register(b1)
{
    float3 g_ChunkOffset;       // chunk origin relative to the camera, meters
    float  g_ChunkPadding;
    int3   g_ChunkOriginVoxels; // world voxel coordinate of the chunk origin (stable ripples)
    int    g_ChunkPadding2;
};

struct VSInput
{
    float3 position : POSITION;
    uint   packed   : FACE;
};

struct VSOutput
{
    float4 position           : SV_Position;
    float3 relative           : TEXCOORD0; // camera-relative world position, meters
    float2 worldVoxel         : TEXCOORD1; // absolute x/z in voxels (for ripples)
    float3 normal             : TEXCOORD2;
    float2 depthFoam          : TEXCOORD3; // depth 0..1 (16 voxels), foam 0..1
    float2 sprite             : TEXCOORD4; // -1..1
    nointerpolation uint kind : TEXCOORD5; // 0 surface, 1 side, 2 droplet
};

float SignedByte(uint v) { return (v > 127 ? int(v) - 256 : int(v)) / 127.0; }

[RootSignature(WATER_ROOT_SIGNATURE)]
VSOutput VSMain(VSInput input)
{
    VSOutput output;
    output.relative   = input.position * g_VoxelSize + g_ChunkOffset;
    output.worldVoxel = input.position.xz + float2(g_ChunkOriginVoxels.xz);
    output.kind       = input.packed >> 30;
    output.sprite     = 0;
    if (output.kind == 2)
    {
        const uint   corner = input.packed & 3;
        const float  radius = ((input.packed >> 8) & 0xFF) / 32.0 * g_VoxelSize;
        const float3 toEye  = normalize(-output.relative);
        const float3 right  = normalize(cross(float3(0, 1, 0), toEye) + float3(1e-5, 0, 0));
        const float3 up     = cross(toEye, right);
        output.sprite   = float2(corner == 0 || corner == 1 ? -1 : 1, corner == 0 || corner == 3 ? -1 : 1);
        output.relative += (right * output.sprite.x + up * output.sprite.y) * radius;
        output.normal    = toEye;
        output.depthFoam = float2(0.1, 0.3);
    }
    else
    {
        const float2 n = float2(SignedByte(input.packed & 0xFF), SignedByte((input.packed >> 8) & 0xFF));
        if (output.kind == 0)
            output.normal = float3(n.x, sqrt(saturate(1.0 - dot(n, n))), n.y);
        else
            output.normal = dot(n, n) > 0.25 ? float3(n.x, 0, n.y) : float3(0, -1, 0);
        output.depthFoam = float2((input.packed >> 16) & 0x7F, (input.packed >> 23) & 0x7F) / 127.0;
    }
    output.position = mul(float4(output.relative, 1.0), g_ViewProjection);
    return output;
}

float4 PSMain(VSOutput input) : SV_Target
{
    const float3 toEye = normalize(-input.relative);
    float3 n = normalize(input.normal);
    float cover = 1.0;
    if (input.kind == 2) // a ball of water
    {
        const float r2 = dot(input.sprite, input.sprite);
        if (r2 >= 1.0)
            discard;
        const float3 right = normalize(cross(float3(0, 1, 0), toEye) + float3(1e-5, 0, 0));
        n = normalize(right * input.sprite.x + cross(toEye, right) * input.sprite.y + toEye * sqrt(1.0 - r2));
        cover = 0.55 * (1.0 - r2 * r2);
    }
    else if (input.kind == 0) // small animated ripples on top of the surface's own waves
    {
        const float2 p = input.worldVoxel;
        const float strength = saturate(input.depthFoam.x * 8.0);
        n = normalize(n + strength * float3(0.05 * sin(p.x * 0.45 + g_Time * 1.7) + 0.03 * sin(p.y * 0.83 - g_Time * 2.3), 0.0,
                                            0.05 * cos(p.y * 0.51 + g_Time * 1.3) + 0.03 * cos(p.x * 0.77 + g_Time * 1.9)));
    }

    const float fresnel = pow(1.0 - saturate(abs(dot(n, toEye))), 4.0);
    const float depth   = input.depthFoam.x;

    const float3 shallow = float3(0.05, 0.19, 0.22);
    const float3 deep    = float3(0.015, 0.09, 0.13);
    const float  sun     = saturate(dot(n, -g_SunDirection));
    // Relative to the light at noon, for which the colors above were chosen.
    const float3 sunLight = g_SunLight / 2.6;
    const float  skyLight = dot(g_SkyColor, float3(0.2126, 0.7152, 0.0722)) / 0.6;
    const float3 body    = lerp(shallow, deep, saturate(depth * 2.0)) * (0.35 * skyLight + 0.65 * sun * sunLight) + g_SkyColor * 0.08;
    const float3 sky     = g_SkyColor * 0.9;
    const float3 halfway = normalize(toEye - g_SunDirection);
    const float  glint   = pow(saturate(dot(n, halfway)), 180.0) * 2.5;

    float3 color = lerp(body, sky, fresnel * 0.7) + glint * sunLight;
    float  alpha = lerp(lerp(0.30, 0.78, saturate(depth * 2.5)), 0.92, fresnel);

    const float  foam      = saturate(input.depthFoam.y);
    const float3 foamColor = 0.55 * skyLight + 0.45 * saturate(-g_SunDirection.y) * sunLight;
    color = lerp(color, foamColor, foam * 0.75);
    alpha = lerp(alpha, 0.95, foam * 0.6) * cover;

    const float fog = saturate(1.0 - exp(-g_FogDensity * length(input.relative)));
    color = lerp(color, g_SkyColor, fog);
    return float4(color, lerp(alpha, cover, fog));
}
