// Shared by the chunk shader and the light volume.
#ifndef NOVA_LIGHTING_HLSLI
#define NOVA_LIGHTING_HLSLI

// Light from the sky (without the sun disc); must match PSSky in Post.hlsl.
float3 SkyRadiance(float3 dir, float3 horizon, float3 zenith)
{
    const float3 sky = lerp(horizon, zenith, pow(saturate(dir.y), 0.45));
    return lerp(sky, horizon * 0.75, saturate(-dir.y * 4.0));
}


// The light volume: a box of 10 cm cells around the camera, addressed toroidally (texel = world
// cell modulo size), so that nothing moves in memory when the camera does. See LightVolume.h.
static const int3 kLightCells = int3(256, 128, 256);
static const float kLightCellMeters = 0.1;
// A second, coarser volume takes over where the first one ends.
static const int3 kFarLightCells = int3(256, 64, 256);
static const float kFarLightCellMeters = 0.4;

// Sky light on surfaces relative to how bright the sky looks (balances it against the sun).
static const float kSkyLight = 0.6;

// Mean light arriving at a surface facing n, from the volume's mean radiance (rgb) and its mean
// luminance times direction (first-order expansion).
float3 LightTowards(float3 mean, float3 direction, float3 n)
{
    const float luminance = dot(mean, float3(0.2126, 0.7152, 0.0722));
    return mean * max(1.0 + 2.0 * dot(direction, n) / max(luminance, 1e-6), 0.05);
}

#endif
