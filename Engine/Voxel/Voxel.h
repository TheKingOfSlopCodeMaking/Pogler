#pragma once

#include "Core/Types.h"

namespace nova::voxel {

// Index into the MaterialRegistry. 0 is always air (empty space).
using MaterialId = u16;
inline constexpr MaterialId kAirMaterial = 0;

// One voxel cell. Deliberately 2 bytes: at 2.5 cm a cubic meter holds 64,000 voxels, so every
// byte per voxel costs 64 KB per cubic meter before compression. Per-voxel extras (damage,
// flags) will live in separate sparse layers rather than widening this struct.
struct Voxel {
    MaterialId material = kAirMaterial;

    [[nodiscard]] constexpr bool IsSolid() const { return material != kAirMaterial; }
    constexpr bool operator==(const Voxel&) const = default;
};
static_assert(sizeof(Voxel) == 2, "Voxel must stay 2 bytes");

inline constexpr Voxel kAir{};

} // namespace nova::voxel
