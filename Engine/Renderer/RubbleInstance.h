#pragma once

#include <DirectXMath.h>

#include <array>

#include "Core/Types.h"

namespace nova {

// One box of rubble on the GPU: where it was, where it is (the shader blends between the two), and
// what it looks like. Matches GrainInput in VoxelChunk.hlsl.
struct RubbleInstance {
    std::array<f32, 3> previous{}; // center, voxels (world)
    std::array<f32, 3> position{};
    std::array<i16, 4> previousRotation{}; // quaternion, snorm
    std::array<i16, 4> rotation{};
    std::array<i16, 3> colorOrigin{};
    u16 material = 0;
    std::array<u8, 3> size{};
    u8 shrink = 0; // drawn smaller by that many 255ths
};
static_assert(sizeof(RubbleInstance) == 52);
inline constexpr u8 kPlacedShrink = 10; // the world has it too: keep the surfaces apart

// A short-lived light (an explosion, a rocket's motor): lights what faces it, casts no shadow.
struct FlashLight {
    DirectX::XMFLOAT3 position{}; // world, meters
    f32 radius = 1.0f;            // meters; nothing beyond
    DirectX::XMFLOAT3 color{};    // linear, HDR
};
inline constexpr size_t kMaxFlashLights = 4;

inline std::array<i16, 4> PackRotation(const DirectX::XMFLOAT4& q) {
    const auto pack = [](f32 v) { return static_cast<i16>(v * 32'767.0f); };
    return {pack(q.x), pack(q.y), pack(q.z), pack(q.w)};
}

} // namespace nova
