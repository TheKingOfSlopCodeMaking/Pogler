#include "Voxel/Hills.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <thread>

#include "Voxel/Chunk.h"
#include "Voxel/Materials.h"
#include "Voxel/Noise.h"
#include "Voxel/VoxelConstants.h"

namespace nova::voxel {
namespace {

constexpr f64 kPerMeter = kVoxelsPerMeter;
constexpr i32 kDirt = 14; // voxels below the surface; stone is what lies deeper

i32 Voxels(f32 meters) { return static_cast<i32>(std::lround(static_cast<f64>(meters) * kPerMeter)); }

f64 Ramp(f64 from, f64 to, f64 v) { return Smooth(std::clamp((v - from) / (to - from), 0.0, 1.0)); }

// Several sizes of bumps on top of each other, 0..1.
f64 Layers(f64 x, f64 z, u32 count, u32 seed) {
    f64 sum = 0.0, all = 0.0, weight = 1.0;
    for (u32 i = 0; i < count; ++i) {
        sum += weight * Noise(x + 17.3 * i, z - 9.1 * i, seed + i);
        all += weight;
        weight *= 0.44;
        x *= 2.03;
        z *= 2.03;
    }
    return sum / all;
}

} // namespace

Hills::Hills(const HillsSettings& settings, std::span<const HillsClearing> clearings) : m_settings(settings) {
    HillsSettings& s = m_settings;
    s.maxX = std::clamp(s.maxX, s.minX + 4.0f, s.minX + kHillsLargest);
    s.maxZ = std::clamp(s.maxZ, s.minZ + 4.0f, s.minZ + kHillsLargest);
    s.hills = std::clamp(s.hills, 0.0f, 40.0f);
    s.scale = std::clamp(s.scale, 4.0f, 100.0f);
    m_x0 = Voxels(s.minX);
    m_z0 = Voxels(s.minZ);
    m_x1 = Voxels(s.maxX);
    m_z1 = Voxels(s.maxZ);
    for (const HillsClearing& c : clearings) {
        const f64 height = Compute(c.x, c.z);
        m_clearings.push_back({c.x, c.z, std::max(1.0, static_cast<f64>(c.radius)), height});
    }

    m_width = (m_x1 - m_x0) / kStep + 2;
    m_depth = (m_z1 - m_z0) / kStep + 2;
    m_heights.resize(static_cast<size_t>(m_width) * static_cast<size_t>(m_depth));
    m_slopes.resize(m_heights.size());
    const auto everywhere = [&](std::vector<f32>& out, const auto& value) {
        const i32 threads = static_cast<i32>(std::clamp(std::thread::hardware_concurrency(), 1u, 16u));
        std::vector<std::jthread> workers;
        for (i32 t = 0; t < threads; ++t) {
            workers.emplace_back([&, t, threads] {
                for (i32 gz = t; gz < m_depth; gz += threads) {
                    for (i32 gx = 0; gx < m_width; ++gx) {
                        out[static_cast<size_t>(gx) + static_cast<size_t>(gz) * static_cast<size_t>(m_width)] = static_cast<f32>(value(gx, gz));
                    }
                }
            });
        }
    };
    everywhere(m_heights, [&](i32 gx, i32 gz) { return Compute((m_x0 + gx * kStep) / kPerMeter, (m_z0 + gz * kStep) / kPerMeter) * kPerMeter; });
    everywhere(m_slopes, [&](i32 gx, i32 gz) {
        constexpr i32 kReach = 2;
        return std::hypot(Grid(gx + kReach, gz) - Grid(gx - kReach, gz), Grid(gx, gz + kReach) - Grid(gx, gz - kReach)) / (2 * kReach * kStep);
    });
}

f64 Hills::Compute(f64 x, f64 z) const {
    const HillsSettings& s = m_settings;
    const f64 f = 1.0 / static_cast<f64>(s.scale), high = s.hills;
    // Bent a little, so that nothing follows the lines of the noise.
    const f64 bentX = x + 0.35 * s.scale * (Noise(x * f * 0.9, z * f * 0.9, s.seed + 40) - 0.5);
    const f64 bentZ = z + 0.35 * s.scale * (Noise(x * f * 0.9 + 31.7, z * f * 0.9, s.seed + 41) - 0.5);
    const f64 bumps = Layers(bentX * f, bentZ * f, 5, s.seed);
    const f64 rolling = 0.38 * std::pow(Ramp(0.25, 0.85, bumps), 1.2);
    // Mountains, in some places only: ridges where the noise passes its middle.
    const f64 where = Ramp(0.50, 0.72, Noise(x * f * 0.42 + 5.1, z * f * 0.42, s.seed + 20));
    const f64 ridge = 1.0 - std::abs(2.0 * Layers(bentX * f * 0.55, bentZ * f * 0.55 + 77.0, 4, s.seed + 30) - 1.0);
    const f64 mountains = 0.78 * where * std::pow(ridge, 2.2);
    // Higher land along the edge.
    const f64 edge = std::min({x - s.minX, z - s.minZ, s.maxX - x, s.maxZ - z});
    const f64 border = std::min(20.0, 0.18 * std::min(s.maxX - s.minX, s.maxZ - s.minZ));
    const f64 rim = (0.25 + 0.5 * bumps) * (1.0 - Ramp(0.0, border, edge));
    f64 height = s.base + high * std::min(1.0, rolling + mountains + rim);
    for (const Level& c : m_clearings) {
        height = std::lerp(c.height, height, Ramp(c.radius, c.radius * 2.0 + 2.0, std::hypot(x - c.x, z - c.z)));
    }
    return height;
}

f32 Hills::Grid(i32 gx, i32 gz) const {
    return m_heights[static_cast<size_t>(std::clamp(gx, 0, m_width - 1)) +
                     static_cast<size_t>(std::clamp(gz, 0, m_depth - 1)) * static_cast<size_t>(m_width)];
}

f64 Hills::Between(const std::vector<f32>& grid, i32 x, i32 z) const {
    const i32 dx = x - m_x0, dz = z - m_z0;
    const i32 gx = FloorDiv(dx, kStep), gz = FloorDiv(dz, kStep);
    const f64 u = static_cast<f64>(dx - gx * kStep) / kStep, v = static_cast<f64>(dz - gz * kStep) / kStep;
    const f32* at = grid.data() + static_cast<size_t>(gx) + static_cast<size_t>(gz) * static_cast<size_t>(m_width);
    return std::lerp(std::lerp(static_cast<f64>(at[0]), static_cast<f64>(at[1]), u),
                     std::lerp(static_cast<f64>(at[m_width]), static_cast<f64>(at[m_width + 1]), u), v);
}

i32 Hills::Top(i32 x, i32 z) const { return static_cast<i32>(std::lround(Between(m_heights, x, z))); }

bool Hills::IsStone(ChunkCoord coord) const {
    const VoxelCoord o = ChunkOrigin(coord);
    if (!Contains(o.x, o.z) || !Contains(o.x + kChunkEdge - 1, o.z + kChunkEdge - 1)) {
        return false;
    }
    const f32 above = static_cast<f32>(o.y + kChunkEdge + kDirt + 1);
    for (i32 gz = (o.z - m_z0) / kStep; gz <= (o.z + kChunkEdge - 1 - m_z0) / kStep + 1; ++gz) {
        for (i32 gx = (o.x - m_x0) / kStep; gx <= (o.x + kChunkEdge - 1 - m_x0) / kStep + 1; ++gx) {
            if (Grid(gx, gz) < above) {
                return false;
            }
        }
    }
    return true;
}

i32 Hills::HighestIn(i32 chunkX, i32 chunkZ) const {
    const i32 x0 = std::max(chunkX * kChunkEdge, m_x0), z0 = std::max(chunkZ * kChunkEdge, m_z0);
    const i32 x1 = std::min((chunkX + 1) * kChunkEdge, m_x1), z1 = std::min((chunkZ + 1) * kChunkEdge, m_z1);
    if (x0 >= x1 || z0 >= z1) {
        return std::numeric_limits<i32>::min();
    }
    // Straight between the points of the grid: the highest is one of them.
    f32 highest = std::numeric_limits<f32>::lowest();
    for (i32 gz = (z0 - m_z0) / kStep; gz <= (z1 - 1 - m_z0) / kStep + 1; ++gz) {
        for (i32 gx = (x0 - m_x0) / kStep; gx <= (x1 - 1 - m_x0) / kStep + 1; ++gx) {
            highest = std::max(highest, Grid(gx, gz));
        }
    }
    return static_cast<i32>(std::lround(highest));
}

u32 Hills::Fill(ChunkCoord coord, std::span<MaterialId> buffer) const {
    const VoxelCoord o = ChunkOrigin(coord);
    if (HighestIn(coord.x, coord.z) <= o.y) {
        return 0;
    }
    u32 solid = 0;
    const f64 base = static_cast<f64>(m_settings.base) * kPerMeter;
    const f64 snow = static_cast<f64>(m_settings.hills) * 0.78;
    const u32 seed = m_settings.seed;
    for (i32 z = std::max(o.z, m_z0); z < std::min(o.z + kChunkEdge, m_z1); ++z) {
        for (i32 x = std::max(o.x, m_x0); x < std::min(o.x + kChunkEdge, m_x1); ++x) {
            const f64 height = Between(m_heights, x, z);
            const i32 top = static_cast<i32>(std::lround(height));
            if (top <= o.y) {
                continue;
            }

            MaterialId skin = materials::Stone;
            if (top - kDirt < o.y + kChunkEdge) { // otherwise it is all stone in this chunk
                const f64 slope = Between(m_slopes, x, z);
                const f64 patches = Noise(x * 0.012, z * 0.012, seed + 90);
                const f64 speckle = Noise(x * 0.11, z * 0.11, seed + 91) + 0.35 * Lattice(x, z, seed + 7);
                const f64 above = (height - base) / kPerMeter;
                if (above + 1.6 * patches + 0.5 * speckle - 1.4 * slope > snow) {
                    skin = materials::Snow;
                } else if (slope + 0.22 * speckle + 0.2 * patches > 0.95) {
                    skin = materials::Stone;
                } else if (slope + 0.22 * speckle + 0.35 * patches > 0.80) {
                    skin = materials::Dirt;
                } else {
                    skin = materials::Grass;
                }
            }
            for (i32 y = o.y; y < std::min(top, o.y + kChunkEdge); ++y) {
                const i32 depth = top - y;
                MaterialId& v = buffer[Chunk::Index(x - o.x, y - o.y, z - o.z)];
                solid += v == kAirMaterial ? 1u : 0u;
                v = depth <= 3 ? skin : depth <= kDirt && skin != materials::Stone ? materials::Dirt : materials::Stone;
            }
        }
    }
    return solid;
}

} // namespace nova::voxel
