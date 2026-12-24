#pragma once

#include <cmath>

#include "Core/Types.h"

namespace nova::voxel {

// Value noise for hills: the same on every machine, any thread.
[[nodiscard]] inline f64 Lattice(i32 x, i32 z, u32 seed) { // 0..1, one value per whole coordinate
    u32 h = static_cast<u32>(x) * 0x9E3779B1u ^ static_cast<u32>(z) * 0x85EBCA77u ^ seed * 0xC2B2AE3Du;
    h = (h ^ (h >> 15)) * 0x2C1B3C6Du;
    h = (h ^ (h >> 12)) * 0x297A2D39u;
    return static_cast<f64>((h ^ (h >> 15)) & 0xFFFFFFu) / static_cast<f64>(0x1000000);
}

[[nodiscard]] inline f64 Smooth(f64 t) { return t * t * t * (t * (t * 6.0 - 15.0) + 10.0); } // t in 0..1

[[nodiscard]] inline f64 Noise(f64 x, f64 z, u32 seed) { // 0..1, smooth between whole coordinates
    const i32 x0 = static_cast<i32>(std::floor(x)), z0 = static_cast<i32>(std::floor(z));
    const f64 u = Smooth(x - x0), v = Smooth(z - z0);
    return std::lerp(std::lerp(Lattice(x0, z0, seed), Lattice(x0 + 1, z0, seed), u),
                     std::lerp(Lattice(x0, z0 + 1, seed), Lattice(x0 + 1, z0 + 1, seed), u), v);
}

} // namespace nova::voxel
