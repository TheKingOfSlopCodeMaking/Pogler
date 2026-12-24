// River.hlsl - the surface of a river or lake: one flat rectangle, drawn after the opaque voxels.
//
// Waves are only in the normal. It mirrors what is on the screen (the ray is followed through the
// depth buffer and picks its color from the last finished frame) and the sky where that finds
// nothing. Boats leave a trail of foam, and no water is drawn inside a hull.

#include "Sky.hlsli"

#define RIVER_ROOT_SIGNATURE \
    "CBV(b0), " \
    "DescriptorTable(SRV(t0)), " \
    "DescriptorTable(SRV(t1)), " \
    "StaticSampler(s0, filter = FILTER_MIN_MAG_MIP_LINEAR, " \
    "addressU = TEXTURE_ADDRESS_CLAMP, addressV = TEXTURE_ADDRESS_CLAMP, addressW = TEXTURE_ADDRESS_CLAMP)"

#define TRAIL_POINTS 48

cbuffer RiverConstants : register(b0)
{
    float4x4 g_ViewProjection;     // camera-relative, jittered
    float4x4 g_PrevViewProjection; // last frame's, relative to its camera
    float4x4 g_ToHull;             // camera-relative -> hull: x -1..1 across, y 0..1 keel to rim, z -1..1 stern to bow
    float4   g_Rect;               // min x, min z, max x, max z, camera-relative (m)
    float3   g_CameraDelta;        // this frame's camera position minus last frame's
    float    g_Level;              // height of the surface, camera-relative
    float3   g_CameraPosition;     // world, for waves that stay in place
    float    g_Time;
    float4   g_SunDirection;       // w: 1 = there is a last frame to mirror
    float4   g_SunColor;           // w: intensity
    float4   g_Horizon;            // w: fog density
    float4   g_Zenith;             // w: stars
    float4   g_CloudDark;          // w: amount
    float4   g_CloudGlow;          // w: 1 = there is a hull
    float4   g_Screen;             // size, 1 / size
    float4   g_TrailBounds;        // min x, min z, max x, max z, camera-relative; w: 0 points = empty (min > max)
    float4   g_Trail[TRAIL_POINTS]; // x, z (camera-relative), age 0..1, strength; newest first
};

Texture2D<float4> g_LastFrame : register(t0);
Texture2D<float>  g_Depth : register(t1);
SamplerState      g_Linear : register(s0);

struct VSOutput
{
    float4 position : SV_Position;
    float3 relative : TEXCOORD0;
};

[RootSignature(RIVER_ROOT_SIGNATURE)]
VSOutput VSMain(uint id : SV_VertexID)
{
    const float2 corner = float2(id == 1 || id == 2 || id == 4 ? 1.0 : 0.0, id == 2 || id == 4 || id == 5 ? 1.0 : 0.0);
    VSOutput output;
    output.relative = float3(lerp(g_Rect.x, g_Rect.z, corner.x), g_Level, lerp(g_Rect.y, g_Rect.w, corner.y));
    output.position = mul(float4(output.relative, 1.0), g_ViewProjection);
    return output;
}

// Slope of a few crossing wave trains; `pixel` = size of a pixel on the water (m), finer waves fade out.
float2 WaveSlope(float2 p, float pixel)
{
    static const float4 waves[7] = { // direction, length (m), steepness
        float4(0.80, 0.60, 3.10, 0.020), float4(-0.45, 0.89, 1.90, 0.024), float4(0.97, -0.24, 1.10, 0.028),
        float4(0.20, 0.98, 0.62, 0.032), float4(-0.86, 0.51, 0.37, 0.036), float4(0.60, -0.80, 0.21, 0.036),
        float4(-0.10, -0.99, 0.13, 0.030)};
    const float2 bend = float2(SkyNoise(p * 0.35 + g_Time * 0.05), SkyNoise(p * 0.35 + 31.0 - g_Time * 0.04)) * 2.5;
    float2 slope = 0.0;
    for (int i = 0; i < 7; ++i)
    {
        const float k = 6.2832 / waves[i].z;
        const float fade = saturate(1.4 - 3.0 * pixel / waves[i].z);
        slope += waves[i].xy * waves[i].w * fade * cos(dot(p + bend, waves[i].xy) * k + g_Time * sqrt(9.81 * k) * 0.8);
    }
    return slope;
}

SkyLook Look()
{
    SkyLook s;
    s.horizon = g_Horizon.xyz;
    s.zenith = g_Zenith.xyz;
    s.sunDirection = g_SunDirection.xyz;
    s.sunColor = g_SunColor.xyz;
    s.sunIntensity = g_SunColor.w;
    s.stars = g_Zenith.w;
    s.cloudDark = g_CloudDark.xyz;
    s.cloudGlow = g_CloudGlow.xyz;
    s.clouds = g_CloudDark.w;
    s.time = g_Time;
    return s;
}

// What the water mirrors in direction `ray` from `start`: rgb, and how sure (0..1).
float4 MirrorScreen(float3 start, float3 ray, float jitter)
{
    if (g_SunDirection.w == 0.0)
    {
        return 0.0;
    }
    const float near = 0.01; // Camera::NearZ, reversed-Z: distance = near / depth
    float previous = 0.0;
    float t = 0.12 * (1.0 + jitter);
    for (int i = 0; i < 40; ++i)
    {
        const float4 clip = mul(float4(start + ray * t, 1.0), g_ViewProjection);
        const float2 uv = clip.xy / clip.w * float2(0.5, -0.5) + 0.5;
        if (clip.w <= near || any(uv < 0.0) || any(uv > 1.0))
        {
            return 0.0;
        }
        const float scene = near / max(g_Depth.SampleLevel(g_Linear, uv, 0), 1e-7);
        if (clip.w > scene && clip.w - scene < 0.35 + (t - previous) * 1.5)
        {
            float a = previous, b = t;
            for (int k = 0; k < 5; ++k)
            {
                const float m = 0.5 * (a + b);
                const float4 c = mul(float4(start + ray * m, 1.0), g_ViewProjection);
                const float  d = near / max(g_Depth.SampleLevel(g_Linear, c.xy / c.w * float2(0.5, -0.5) + 0.5, 0), 1e-7);
                if (c.w > d) b = m; else a = m;
            }
            const float4 last = mul(float4(start + ray * b + g_CameraDelta, 1.0), g_PrevViewProjection);
            const float2 lastUv = last.xy / last.w * float2(0.5, -0.5) + 0.5;
            const float2 edge = saturate(min(lastUv, 1.0 - lastUv) * 12.0);
            return float4(g_LastFrame.SampleLevel(g_Linear, lastUv, 0).rgb, edge.x * edge.y);
        }
        previous = t;
        t *= 1.17;
    }
    return 0.0;
}

// Foam where a boat passed: churned water along its path, and two arms spreading from it.
float Wake(float2 p, float2 world)
{
    if (any(p < g_TrailBounds.xy) || any(p > g_TrailBounds.zw))
    {
        return 0.0;
    }
    float foam = 0.0;
    for (int i = 0; i + 1 < TRAIL_POINTS; ++i)
    {
        const float4 a = g_Trail[i], b = g_Trail[i + 1];
        if (b.w <= 0.0)
        {
            break;
        }
        const float2 ab = b.xy - a.xy;
        const float  along = saturate(dot(p - a.xy, ab) / max(dot(ab, ab), 1e-5));
        const float  d = length(p - a.xy - ab * along);
        const float  age = lerp(a.z, b.z, along), strength = lerp(a.w, b.w, along);
        const float  width = 0.28 + 1.1 * age, arm = 0.45 + 4.0 * age;
        const float  churn = (1.0 - smoothstep(width * 0.4, width, d)) * (1.0 - age);
        const float  arms = (1.0 - smoothstep(0.0, 0.10 + 0.5 * age, abs(d - arm))) * 0.55 * (1.0 - age) * (1.0 - age) * smoothstep(0.02, 0.12, age);
        foam = max(foam, max(churn, arms) * strength);
    }
    if (foam <= 0.0)
    {
        return 0.0;
    }
    // Bubbles in clumps: the thinner the foam, the more holes it has.
    const float clumps = SkyFbm(world * 3.5 + g_Time * 0.12, 3);
    const float bubbles = SkyFbm(world * 17.0 - g_Time * 0.25, 2);
    const float pattern = clumps * 0.55 + bubbles * 0.45;
    const float hole = 0.78 - 0.52 * foam;
    return saturate(foam * 1.4) * smoothstep(hole - 0.10, hole + 0.16, pattern) * 0.8;
}

float4 PSMain(VSOutput input) : SV_Target
{
    if (g_CloudGlow.w > 0.0)
    {
        const float3 h = mul(float4(input.relative, 1.0), g_ToHull).xyz;
        // The shape of the motorboat (Models/motorboat.rhai): pointed bow, rising keel, V-shaped bottom.
        const float s = saturate((h.z + 1.0) * 1.25 - 1.5);
        const float keel = 0.7 * s * s;
        const float rise = (h.y - keel) / (1.0 - keel);
        const float beam = 1.0 - pow(saturate(h.z), 2.6);
        const float width = beam * (rise < 0.35 ? 0.12 + 0.74 * rise / 0.35 : 0.86 + 0.14 * (rise - 0.35) / 0.65) - 0.03;
        if (abs(h.z) < 1.0 && rise > 0.0 && h.y < 1.3 && abs(h.x) < width)
        {
            discard; // dry inside the boat
        }
    }
    const float  away = length(input.relative);
    const float3 toEye = -input.relative / away;
    const float2 world = input.relative.xz + g_CameraPosition.xz;
    const float  pixel = away * 1.4 * g_Screen.w / max(abs(toEye.y), 0.05);
    const float2 slope = WaveSlope(world, pixel);
    const bool   below = toEye.y < 0.0;
    const float3 n = normalize(float3(-slope.x, 1.0, -slope.y)) * (below ? -1.0 : 1.0);

    const float  facing = saturate(dot(n, toEye));
    const float  fresnel = 0.02 + 0.98 * pow(1.0 - facing, 5.0);
    const float  noise = frac(52.9829189 * frac(dot(input.position.xy + 5.588238 * fmod(g_Time * 60.0, 64.0), float2(0.06711056, 0.00583715))));

    const SkyLook look = Look();
    float3 ray = reflect(-toEye, n);
    ray.y = max(ray.y, 0.015); // steep waves would look into the water
    ray = normalize(ray);
    float3 mirrored = SkyColor(ray, look, false, 4);
    const float4 screen = below ? 0.0 : MirrorScreen(input.relative, ray, noise);
    mirrored = lerp(mirrored, min(screen.rgb, 12.0), screen.a);

    // The water's own color, lit by the sky and the sun; the bed shows through near the shore.
    const float  skyLight = dot(lerp(look.horizon, look.zenith, 0.5), float3(0.2126, 0.7152, 0.0722));
    const float  sun = saturate(dot(n, -look.sunDirection)) * look.sunIntensity;
    const float3 body = float3(0.030, 0.115, 0.150) * (1.6 * skyLight + 0.30 * sun) + lerp(look.horizon, look.zenith, 0.6) * 0.03;
    const float3 halfway = normalize(toEye - look.sunDirection);
    const float  glint = pow(saturate(dot(n, halfway)), 350.0) * 3.0 * look.sunIntensity;
    float3 color = lerp(body, mirrored, fresnel) + glint * look.sunColor;

    const float sceneDistance = 0.01 / max(g_Depth.Load(int3(input.position.xy, 0)), 1e-7);
    const float thickness = max(0.0, sceneDistance - input.position.w) * away / max(input.position.w, 1e-3);
    float alpha = lerp(1.0 - exp(-thickness * 2.2), 1.0, fresnel);

    const float foam = max(Wake(input.relative.xz, world), (1.0 - smoothstep(0.0, 0.05, thickness)) * 0.35);
    const float3 white = 0.75 * (skyLight * 1.4 + 0.35 * sun * look.sunColor);
    color = lerp(color, white, foam * 0.85);
    alpha = max(alpha, foam);

    const float fog = 1.0 - exp(-g_Horizon.w * away);
    color = lerp(color, look.horizon, fog);
    return float4(color, lerp(alpha, 1.0, fog));
}
