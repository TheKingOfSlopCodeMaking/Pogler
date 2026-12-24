// Sky.hlsli - the sky seen in a direction: gradient, clouds, sun or moon, stars. Shared by the sky pass
// (Post.hlsl) and the river's reflections (River.hlsl).
#ifndef NOVA_SKY_HLSLI
#define NOVA_SKY_HLSLI

struct SkyLook
{
    float3 horizon;
    float3 zenith;
    float3 sunDirection; // light travel
    float3 sunColor;
    float  sunIntensity;
    float  stars;
    float3 cloudDark;    // the shaded side
    float3 cloudGlow;    // lit by the low sun
    float  clouds;       // 0 = none .. 1 = overcast
    float  time;
};

// Stars: at most one per cell of a grid on the unit sphere, a soft dot of about two pixels so that
// TAA does not make it flicker.
float3 Stars(float3 dir)
{
    const float3 p = dir * 110.0;
    const float3 cell = floor(p);
    float3 h = frac(cell * float3(0.1031, 0.1030, 0.0973));
    h += dot(h, h.yxz + 33.33);
    const float3 random = frac((h.xxy + h.yxx) * h.zyx);
    if (random.x < 0.985)
    {
        return 0.0;
    }
    const float3 center = cell + 0.3 + 0.4 * random.yzy;
    const float dot2 = saturate(1.0 - length(p - normalize(center) * 110.0) / 0.22);
    const float brightness = 0.15 + 1.6 * random.y * random.y * random.y;
    return lerp(float3(1.0, 0.82, 0.62), float3(0.7, 0.84, 1.0), random.z) * brightness * dot2 * dot2;
}

float SkyHash(float2 p)
{
    float3 q = frac(p.xyx * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return frac((q.x + q.y) * q.z);
}

float SkyNoise(float2 p)
{
    const float2 i = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(SkyHash(i), SkyHash(i + float2(1, 0)), f.x), lerp(SkyHash(i + float2(0, 1)), SkyHash(i + float2(1, 1)), f.x), f.y);
}

float SkyFbm(float2 p, int octaves)
{
    float sum = 0.0, weight = 0.5;
    for (int i = 0; i < octaves; ++i)
    {
        sum += weight * SkyNoise(p);
        p = float2(p.x * 1.62 + p.y * 1.18, p.y * 1.62 - p.x * 1.18) + 7.3; // turned a little every time
        weight *= 0.5;
    }
    return sum;
}

float3 SkyColor(float3 dir, SkyLook s, bool disc, int octaves)
{
    const float up = dir.y;
    float3 sky = lerp(s.horizon, s.zenith, pow(saturate(up), 0.45));
    sky = lerp(sky, s.horizon * 0.75, saturate(-up * 4.0)); // below the horizon

    const float3 toSun = -s.sunDirection;
    const float  cosAngle = dot(dir, toSun);
    const float  sun = disc ? smoothstep(0.99975, 0.99990, cosAngle) : 0.0;
    const float  glow = pow(saturate(cosAngle), 96.0) * 0.8 + pow(saturate(cosAngle), 8.0) * 0.12;
    float3 light = s.sunColor * s.sunIntensity * (sun * 20.0 + glow * lerp(1.0, 0.35, s.stars));
    if (s.stars > 0.0)
    {
        light += Stars(dir) * s.stars * (1.0 - sun) * smoothstep(0.02, 0.35, up);
    }
    if (s.clouds > 0.0 && up > 0.0)
    {
        // A flat layer, drawn out by the wind. Its thin edges catch the light from below.
        const float2 p = dir.xz / (up + 0.16) * float2(0.75, 1.5) + float2(s.time * 0.006, 3.0);
        const float2 bend = float2(SkyFbm(p * 0.9, 3), SkyFbm(p * 0.9 + 19.7, 3));
        const float body = SkyFbm(p * 1.5 + bend * 2.2, octaves);
        const float cover = smoothstep(0.78 - 0.5 * s.clouds, 1.0 - 0.45 * s.clouds, body);
        const float glowing = smoothstep(0.50, 0.66, SkyFbm(p * 0.8 + bend * 1.6 + 41.0, 4)) * (1.0 - 0.55 * cover);
        const float3 cloud = lerp(s.cloudDark, s.cloudGlow, saturate(glowing + 0.35 * pow(saturate(cosAngle), 4.0)));
        const float amount = cover * smoothstep(0.015, 0.16, up) * 0.93;
        sky = lerp(sky, cloud, amount);
        light *= 1.0 - amount;
    }
    return sky + light;
}

#endif
