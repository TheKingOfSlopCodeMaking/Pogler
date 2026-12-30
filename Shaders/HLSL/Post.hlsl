// Post.hlsl - full-screen passes, all sharing one root signature:
//   sky (into the HDR scene target, first), SSAO + blur (from the prepass depth), TAA resolve,
//   bloom down/upsampling, velocity (for DLSS), and tone mapping into the sRGB or the HDR10 back buffer.
//
// Bindings: b0 = 32 root constants (per pass, see each shader), b1 = per-frame camera data
// (upload ring), t0..t3 = one SRV table each, s0 = linear clamp sampler.

#define POST_ROOT_SIGNATURE \
    "RootConstants(num32BitConstants = 32, b0), " \
    "CBV(b1), " \
    "DescriptorTable(SRV(t0)), " \
    "DescriptorTable(SRV(t1)), " \
    "DescriptorTable(SRV(t2)), " \
    "DescriptorTable(SRV(t3)), " \
    "StaticSampler(s0, filter = FILTER_MIN_MAG_MIP_LINEAR, " \
    "addressU = TEXTURE_ADDRESS_CLAMP, addressV = TEXTURE_ADDRESS_CLAMP, addressW = TEXTURE_ADDRESS_CLAMP)"

// Per-pass constants (meaning of each slot documented at the shader that reads it).
cbuffer PassConstants : register(b0)
{
    float4x4 g_Matrix;
    float4   g_Params0;
    float4   g_Params1;
    float4   g_Params2;
    float4   g_Params3;
};

// Per-frame camera data. All positions are camera-relative (camera at the origin).
cbuffer FrameData : register(b1)
{
    float4x4 g_ViewProjection;          // jittered (what the scene was rendered with)
    float4x4 g_InvViewProjection;       // inverse of the jittered one
    float4x4 g_ViewProjectionNoJitter;  // this frame, without jitter
    float4x4 g_PrevViewProjectionNoJitter; // last frame (relative to last frame's camera)
    float3   g_CameraDelta;             // this frame's camera position minus last frame's
    float    g_FrameIndex;
    float4   g_ScreenSize;              // width, height, 1/width, 1/height
    float4   g_FrameParams;             // x: 1 if history is valid, y: SSAO radius (m), z: SSAO strength
    float4   g_CloudDark;               // color, amount (0 = no clouds)
    float4   g_CloudGlow;               // color, time (s)
};

#include "Sky.hlsli"

Texture2D<float4> g_Input0 : register(t0);
Texture2D<float4> g_Input1 : register(t1);
Texture2D<float4> g_Input2 : register(t2);
Texture2D<float4> g_Input3 : register(t3);
SamplerState      g_Linear : register(s0);

struct FullscreenOutput
{
    float4 position : SV_Position;
    float2 ndc      : TEXCOORD0;
    float2 uv       : TEXCOORD1;
};

// One triangle covering the screen: (-1,-1) (-1,3) (3,-1).
[RootSignature(POST_ROOT_SIGNATURE)]
FullscreenOutput VSFullscreen(uint vertexId : SV_VertexID)
{
    const float2 ndc = float2(vertexId == 2 ? 3.0 : -1.0, vertexId == 1 ? 3.0 : -1.0);
    FullscreenOutput output;
    output.position = float4(ndc, 0.0, 1.0);
    output.ndc = ndc;
    output.uv = ndc * float2(0.5, -0.5) + 0.5;
    return output;
}

// ---------------------------------------------------------------------------------------------
// Sky. g_Matrix = inverse camera-relative view-projection; g_Params0.xyz = sun direction (light
// travel); g_Params1 = horizon color, sun intensity; g_Params2 = zenith color, stars;
// g_Params3.xyz = sun color. At night the "sun" is the moon.

float4 PSSky(FullscreenOutput input) : SV_Target
{
    // A point on the near plane (reversed-Z: depth 1) seen through this pixel; the camera is at
    // the origin, so its position is the view direction.
    const float4 nearPoint = mul(float4(input.ndc, 1.0, 1.0), g_Matrix);
    SkyLook s;
    s.horizon = g_Params1.xyz;
    s.zenith = g_Params2.xyz;
    s.sunDirection = g_Params0.xyz;
    s.sunColor = g_Params3.xyz;
    s.sunIntensity = g_Params1.w;
    s.stars = g_Params2.w;
    s.cloudDark = g_CloudDark.xyz;
    s.cloudGlow = g_CloudGlow.xyz;
    s.clouds = g_CloudDark.w;
    s.time = g_CloudGlow.w;
    return float4(SkyColor(normalize(nearPoint.xyz / nearPoint.w), s, true, 6), 1.0);
}

// ---------------------------------------------------------------------------------------------
// Reconstruction helpers (t0 = depth for the SSAO passes, t2 = depth for TAA).

float3 PositionFromDepth(float2 uv, float depth)
{
    const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 p = mul(float4(ndc, max(depth, 1e-7), 1.0), g_InvViewProjection);
    return p.xyz / p.w;
}

float DepthAt0(int2 pixel) { return g_Input0.Load(int3(pixel, 0)).r; }

float3 PositionAt0(int2 pixel)
{
    return PositionFromDepth((float2(pixel) + 0.5) * g_ScreenSize.zw, DepthAt0(pixel));
}

// Per-pixel noise in [0, 1) (Jimenez' interleaved gradient noise), varied per frame so TAA
// averages it away.
float InterleavedGradientNoise(float2 pixel)
{
    pixel += g_FrameIndex * 5.588238;
    return frac(52.9829189 * frac(dot(pixel, float2(0.06711056, 0.00583715))));
}

// ---------------------------------------------------------------------------------------------
// SSAO, rendered at half resolution. t0 = full-resolution depth (prepass). Output: 1 = open,
// 0 = fully occluded.

static const int kSsaoSamples = 12;

float4 PSSsao(FullscreenOutput input) : SV_Target
{
    const int2 pixel = int2(input.position.xy) * 2; // the full-resolution pixel this texel stands for
    const float depth = DepthAt0(pixel);
    if (depth <= 0.0)
    {
        return 1.0; // sky
    }
    const float3 p = PositionAt0(pixel);

    // Normal from neighbouring depths: on each axis take the smaller difference, so silhouette
    // edges do not bend the normal.
    const float3 r = PositionAt0(pixel + int2(1, 0)) - p;
    const float3 l = p - PositionAt0(pixel - int2(1, 0));
    const float3 d = PositionAt0(pixel + int2(0, 1)) - p;
    const float3 u = p - PositionAt0(pixel - int2(0, 1));
    const float3 dx = dot(r, r) < dot(l, l) ? r : l;
    const float3 dy = dot(d, d) < dot(u, u) ? d : u;
    float3 n = normalize(cross(dy, dx));
    if (dot(n, -p) < 0.0)
    {
        n = -n;
    }

    // Random rotation around the normal.
    const float angle = InterleavedGradientNoise(input.position.xy) * 6.2831853;
    float3 tangent = normalize(abs(n.y) < 0.99 ? cross(n, float3(0, 1, 0)) : cross(n, float3(1, 0, 0)));
    float3 bitangent = cross(n, tangent);
    const float c = cos(angle), s = sin(angle);
    const float3 t = tangent * c + bitangent * s;
    const float3 b = cross(n, t);

    const float radius = g_FrameParams.y;
    float occlusion = 0.0;
    [unroll] for (int i = 0; i < kSsaoSamples; ++i)
    {
        // Points spread over the hemisphere, denser near the center (golden-angle spiral).
        const float fi = (float(i) + 0.5) / kSsaoSamples;
        const float phi = float(i) * 2.3999632;
        const float rr = sqrt(fi);
        const float h = sqrt(saturate(1.0 - fi)) * 0.9 + 0.1;
        const float3 k = float3(cos(phi) * rr, sin(phi) * rr, h) * lerp(0.15, 1.0, fi * fi);
        const float3 samplePoint = p + (t * k.x + b * k.y + n * k.z) * radius;

        const float4 clip = mul(float4(samplePoint, 1.0), g_ViewProjection);
        const float2 uv = clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
        if (any(uv < 0.0) || any(uv > 1.0))
        {
            continue;
        }
        const int2 samplePixel = int2(uv * g_ScreenSize.xy);
        const float sceneDepth = DepthAt0(samplePixel);
        const float sampleDepth = clip.z / clip.w;
        if (sceneDepth > sampleDepth * 1.0001) // reversed-Z: the scene is in front of the sample
        {
            const float3 scenePoint = PositionFromDepth((float2(samplePixel) + 0.5) * g_ScreenSize.zw, sceneDepth);
            const float range = saturate(radius / max(length(scenePoint - p), 1e-4));
            occlusion += range * range;
        }
    }
    const float ao = 1.0 - g_FrameParams.z * occlusion / kSsaoSamples;
    return saturate(ao);
}

// Depth-aware blur and upsampling of the half-resolution SSAO in one pass (t0 = raw AO, t1 = full
// resolution depth). Texel q of the raw AO was computed for full-resolution pixel 2q. The 4x4
// nearest texels are weighted by a tent and by their relative depth difference, so occlusion does
// not bleed across silhouettes.
float4 PSSsaoBlur(FullscreenOutput input) : SV_Target
{
    const int2 pixel = int2(input.position.xy);
    const float centerDepth = g_Input1.Load(int3(pixel, 0)).r;
    if (centerDepth <= 0.0)
    {
        return 1.0;
    }
    const float2 center = float2(pixel) * 0.5;
    const int2 base = pixel / 2 - 1;
    float sum = 0.0, weight = 0.0;
    [unroll] for (int y = 0; y < 4; ++y)
    {
        [unroll] for (int x = 0; x < 4; ++x)
        {
            const int2 q = base + int2(x, y);
            const float d = g_Input1.Load(int3(q * 2, 0)).r;
            if (d <= 0.0)
            {
                continue; // sky, or outside the screen
            }
            const float2 tent = saturate(1.0 - abs(float2(q) - center) * 0.5);
            // The small constant only matters when no texel lies on this surface (features thinner
            // than two pixels): then the plain average is used.
            const float w = tent.x * tent.y * (exp(-abs(d - centerDepth) / (centerDepth * 0.02 + 1e-6)) + 1e-4);
            sum += g_Input0.Load(int3(q, 0)).r * w;
            weight += w;
        }
    }
    return weight > 0.0 ? sum / weight : 1.0;
}
// ---------------------------------------------------------------------------------------------
// TAA resolve. t0 = this frame's HDR color (jittered), t1 = history (resolved last frame),
// t2 = depth. The history is reprojected with the camera motion (static world), clamped to
// this frame's 3x3 neighbourhood (in YCoCg) and blended in with luminance weighting.

float3 RgbToYCoCg(float3 c)
{
    return float3(0.25 * c.r + 0.5 * c.g + 0.25 * c.b, 0.5 * c.r - 0.5 * c.b, -0.25 * c.r + 0.5 * c.g - 0.25 * c.b);
}

float3 YCoCgToRgb(float3 c)
{
    return float3(c.x + c.y - c.z, c.x + c.z, c.x - c.y - c.z);
}

float4 PSTaa(FullscreenOutput input) : SV_Target
{
    const int2 pixel = int2(input.position.xy);
    const float3 current = g_Input0.Load(int3(pixel, 0)).rgb;

    // Neighbourhood bounds (and the closest depth, for reprojection along silhouettes).
    float3 lo = 1e9, hi = -1e9;
    float closestDepth = 0.0;
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            const float3 c = RgbToYCoCg(g_Input0.Load(int3(pixel + int2(x, y), 0)).rgb);
            lo = min(lo, c);
            hi = max(hi, c);
            closestDepth = max(closestDepth, g_Input2.Load(int3(pixel + int2(x, y), 0)).r); // reversed-Z
        }
    }

    // Where was this surface last frame? (Sky: depth 0 reconstructs a point very far away.)
    const float3 p = PositionFromDepth(input.uv, closestDepth);
    const float4 prevClip = mul(float4(p + g_CameraDelta, 1.0), g_PrevViewProjectionNoJitter);
    const float4 currClip = mul(float4(p, 1.0), g_ViewProjectionNoJitter);
    const float2 prevUv = prevClip.xy / prevClip.w * float2(0.5, -0.5) + 0.5;
    const float2 currUv = currClip.xy / currClip.w * float2(0.5, -0.5) + 0.5;
    const float2 historyUv = input.uv + (prevUv - currUv);

    if (g_FrameParams.x < 0.5 || any(historyUv < 0.0) || any(historyUv > 1.0))
    {
        return float4(current, 1.0);
    }
    float3 history = g_Input1.SampleLevel(g_Linear, historyUv, 0).rgb;
    history = YCoCgToRgb(clamp(RgbToYCoCg(history), lo, hi));

    // Weight by inverse luminance (Karis) so bright flickering pixels do not dominate.
    const float currentWeight = 0.1 / (1.0 + RgbToYCoCg(current).x);
    const float historyWeight = 0.9 / (1.0 + RgbToYCoCg(history).x);
    return float4((current * currentWeight + history * historyWeight) / (currentWeight + historyWeight), 1.0);
}

// ---------------------------------------------------------------------------------------------
// Bloom. Downsample: t0 = source; g_Params0.xy = source texel size, .z = threshold (0 = none),
// .w = soft knee. 13-tap filter (Jimenez, "Next generation post processing in Call of Duty").

float3 SoftThreshold(float3 color, float threshold, float knee)
{
    const float brightness = max(color.r, max(color.g, color.b));
    float soft = brightness - threshold + knee;
    soft = clamp(soft, 0.0, 2.0 * knee);
    soft = soft * soft / (4.0 * knee + 1e-5);
    const float contribution = max(soft, brightness - threshold) / max(brightness, 1e-5);
    return color * contribution;
}

float4 PSBloomDownsample(FullscreenOutput input) : SV_Target
{
    const float2 t = g_Params0.xy;
    const float2 uv = input.uv;
    const float3 a = g_Input0.SampleLevel(g_Linear, uv + t * float2(-2, -2), 0).rgb;
    const float3 b = g_Input0.SampleLevel(g_Linear, uv + t * float2( 0, -2), 0).rgb;
    const float3 c = g_Input0.SampleLevel(g_Linear, uv + t * float2( 2, -2), 0).rgb;
    const float3 d = g_Input0.SampleLevel(g_Linear, uv + t * float2(-2,  0), 0).rgb;
    const float3 e = g_Input0.SampleLevel(g_Linear, uv, 0).rgb;
    const float3 f = g_Input0.SampleLevel(g_Linear, uv + t * float2( 2,  0), 0).rgb;
    const float3 g = g_Input0.SampleLevel(g_Linear, uv + t * float2(-2,  2), 0).rgb;
    const float3 h = g_Input0.SampleLevel(g_Linear, uv + t * float2( 0,  2), 0).rgb;
    const float3 i = g_Input0.SampleLevel(g_Linear, uv + t * float2( 2,  2), 0).rgb;
    const float3 j = g_Input0.SampleLevel(g_Linear, uv + t * float2(-1, -1), 0).rgb;
    const float3 k = g_Input0.SampleLevel(g_Linear, uv + t * float2( 1, -1), 0).rgb;
    const float3 l = g_Input0.SampleLevel(g_Linear, uv + t * float2(-1,  1), 0).rgb;
    const float3 m = g_Input0.SampleLevel(g_Linear, uv + t * float2( 1,  1), 0).rgb;
    float3 color = e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
    if (g_Params0.z > 0.0)
    {
        color = SoftThreshold(color, g_Params0.z, g_Params0.w);
    }
    return float4(color, 1.0);
}

// Upsample: t0 = the smaller level; g_Params0.xy = its texel size, .z = filter radius in texels.
// 3x3 tent; the result is added (blend state) onto the larger level.
float4 PSBloomUpsample(FullscreenOutput input) : SV_Target
{
    const float2 t = g_Params0.xy * g_Params0.z;
    const float2 uv = input.uv;
    float3 color = g_Input0.SampleLevel(g_Linear, uv, 0).rgb * 4.0;
    color += (g_Input0.SampleLevel(g_Linear, uv + t * float2(-1, 0), 0).rgb + g_Input0.SampleLevel(g_Linear, uv + t * float2(1, 0), 0).rgb +
              g_Input0.SampleLevel(g_Linear, uv + t * float2(0, -1), 0).rgb + g_Input0.SampleLevel(g_Linear, uv + t * float2(0, 1), 0).rgb) * 2.0;
    color += g_Input0.SampleLevel(g_Linear, uv + t * float2(-1, -1), 0).rgb + g_Input0.SampleLevel(g_Linear, uv + t * float2(1, -1), 0).rgb +
             g_Input0.SampleLevel(g_Linear, uv + t * float2(-1, 1), 0).rgb + g_Input0.SampleLevel(g_Linear, uv + t * float2(1, 1), 0).rgb;
    return float4(color / 16.0, 1.0);
}

// ---------------------------------------------------------------------------------------------
// Velocity (for DLSS). t0 = depth. Where what a pixel shows was in the last frame, minus where it is, in
// pixels, without the jitter. Things that move by themselves are drawn over it (VoxelMotion.hlsl).

float2 PSVelocity(FullscreenOutput input) : SV_Target
{
    const float3 p = PositionFromDepth(input.uv, DepthAt0(int2(input.position.xy))); // the sky: very far away
    const float4 before = mul(float4(p + g_CameraDelta, 1.0), g_PrevViewProjectionNoJitter);
    const float4 now = mul(float4(p, 1.0), g_ViewProjectionNoJitter);
    return (before.xy / before.w - now.xy / now.w) * float2(0.5, -0.5) * g_ScreenSize.xy;
}

// ---------------------------------------------------------------------------------------------
// Tone mapping. t0 = resolved HDR scene, t1 = bloom (half resolution, upsampled chain),
// t2 = SSAO (debug view); g_Params0.x = exposure, .y = bloom intensity, .z = debug view
// (1 = SSAO, 2 = bloom), .w = 1 if the target takes encoded colors; g_Params1.xy = size of the scene if it has to be scaled, else 0;
// HDR only: g_Params1.z = nits of white paper, .w = of the brightest spot.

// ACES filmic curve (Narkowicz' fit): soft highlight roll-off, slight contrast.
float3 AcesFilm(float3 x)
{
    const float a = 2.51, b = 0.03, c = 2.43, d = 0.59, e = 0.14;
    return saturate((x * (a * x + b)) / (x * (c * x + d) + e));
}

// Catmull-Rom with nine bilinear samples: sharper than the hardware's filter when the scene is smaller than
// the screen.
float3 SceneScaled(float2 uv, float2 size)
{
    const float2 at = uv * size;
    const float2 center = floor(at - 0.5) + 0.5;
    const float2 f = at - center;
    const float2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f));
    const float2 w1 = 1.0 + f * f * (-2.5 + 1.5 * f);
    const float2 w2 = f * (0.5 + f * (2.0 - 1.5 * f));
    const float2 w3 = f * f * (-0.5 + 0.5 * f);
    const float2 middle = w1 + w2;
    const float2 x[3] = {(center - 1.0) / size, (center + w2 / middle) / size, (center + 2.0) / size};
    const float2 w[3] = {w0, middle, w3};
    float3 color = 0.0;
    [unroll] for (int j = 0; j < 3; ++j)
    {
        [unroll] for (int i = 0; i < 3; ++i)
        {
            color += g_Input0.SampleLevel(g_Linear, float2(x[i].x, x[j].y), 0).rgb * (w[i].x * w[j].y);
        }
    }
    return max(color, 0.0); // the filter overshoots at hard edges
}

// The scene with its bloom, exposed.
float3 Exposed(FullscreenOutput input)
{
    float3 hdr = g_Params1.x > 0.0 ? SceneScaled(input.uv, g_Params1.xy) : g_Input0.Load(int3(input.position.xy, 0)).rgb;
    hdr += g_Input1.SampleLevel(g_Linear, input.uv, 0).rgb * g_Params0.y;
    return hdr * g_Params0.x;
}

// The debug views, in the same range as the picture (0..1).
bool DebugView(FullscreenOutput input, out float3 color)
{
    color = 0.0;
    if (g_Params0.z > 0.5 && g_Params0.z < 1.5)
    {
        color = g_Input2.SampleLevel(g_Linear, input.uv, 0).rrr;
    }
    else if (g_Params0.z > 1.5)
    {
        color = AcesFilm(g_Input1.SampleLevel(g_Linear, input.uv, 0).rgb * g_Params0.y * 8.0);
    }
    return g_Params0.z > 0.5;
}

float4 PSTonemap(FullscreenOutput input) : SV_Target
{
    float3 color;
    if (!DebugView(input, color))
    {
        color = AcesFilm(Exposed(input));
    }
    // Output is linear; the sRGB render target view applies the transfer curve, if there is one.
    if (g_Params0.w > 0.5)
    {
        color = lerp(color * 12.92, 1.055 * pow(color, 1.0 / 2.4) - 0.055, step(0.0031308, color));
    }
    return float4(color, 1.0);
}

// Linear Rec. 709 color in nits -> HDR10: Rec. 2020 primaries, PQ curve (SMPTE ST 2084).
float3 ToHdr10(float3 nits)
{
    const float3x3 to2020 = {0.627404, 0.329283, 0.043313,
                             0.069097, 0.919540, 0.011362,
                             0.016391, 0.088013, 0.895595};
    const float3 y = pow(saturate(mul(to2020, nits) / 10000.0), 0.1593017578);
    return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), 78.84375);
}

// The same look as on an ordinary screen up to white paper; what is brighter (the sun, lamps, glints) goes on
// up to what the screen can do instead of being cut off.
float4 PSTonemapHdr(FullscreenOutput input) : SV_Target
{
    const float paper = g_Params1.z;
    float3 color;
    if (!DebugView(input, color))
    {
        const float3 x = Exposed(input);
        const float room = g_Params1.w / paper - 1.0;
        float3 over = max(x - 0.8, 0.0);
        over = over * over / (over + 1.0);
        color = AcesFilm(x) + room * (1.0 - exp(-0.6 * over / room));
    }
    return float4(ToHdr10(color * paper), 1.0);
}

// The user interface over the finished picture. t0 = its colors, sRGB-encoded and premultiplied with alpha;
// g_Params0.x = 1 for an HDR10 target, .y = nits of white paper, .z = 1 if its alpha is to be ignored.
float4 PSComposite(FullscreenOutput input) : SV_Target
{
    float4 ui = g_Input0.Load(int3(input.position.xy, 0));
    if (g_Params0.z > 0.5)
    {
        ui.a = 1.0;
    }
    if (g_Params0.x < 0.5 || ui.a <= 0.0)
    {
        return ui;
    }
    const float3 encoded = saturate(ui.rgb / ui.a);
    const float3 color = lerp(encoded / 12.92, pow((encoded + 0.055) / 1.055, 2.4), step(0.04045, encoded));
    return float4(ToHdr10(color * g_Params0.y) * ui.a, ui.a);
}
