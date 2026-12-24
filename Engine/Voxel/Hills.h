#pragma once

#include <array>
#include <span>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Coordinates.h"
#include "Voxel/Voxel.h"

namespace nova::voxel {

// A large hilly landscape as the ground of a scene: meadows and rolling hills, rocky mountains with snow
// on top, and higher land all around, so that nobody walks off its edge by accident. All lengths are meters.
struct HillsSettings {
    f32 minX = -50, minZ = -50, maxX = 50, maxZ = 50;
    f32 base = 0.5f;   // the lowest ground
    f32 hills = 12.0f; // the highest above that, about
    f32 scale = 24.0f; // from hill to hill, about
    u32 seed = 1;
};
// A place made level, at the height the land has in its middle.
struct HillsClearing {
    f32 x = 0, z = 0, radius = 8;
};
inline constexpr f32 kHillsLargest = 400.0f; // meters, of a side

// The heights are computed once, on a grid of 10 cm; everything after that is quick and may be asked on any
// thread.
class Hills {
public:
    explicit Hills(const HillsSettings& settings, std::span<const HillsClearing> clearings = {});

    [[nodiscard]] const HillsSettings& Settings() const { return m_settings; }
    [[nodiscard]] bool Contains(i32 x, i32 z) const { return x >= m_x0 && z >= m_z0 && x < m_x1 && z < m_z1; }
    // The first voxel of air above the ground (only where it Contains).
    [[nodiscard]] i32 Top(i32 x, i32 z) const;
    // The highest Top in a column of chunks; the lowest i32 where there is no land.
    [[nodiscard]] i32 HighestIn(i32 chunkX, i32 chunkZ) const;
    // Whether a chunk lies so deep that it is stone and nothing else.
    [[nodiscard]] bool IsStone(ChunkCoord coord) const;
    // Fills what is ground in a chunk (Chunk::Index order), from any depth up. Returns how many voxels of air became solid.
    u32 Fill(ChunkCoord coord, std::span<MaterialId> buffer) const;
    [[nodiscard]] std::array<i32, 4> Bounds() const { return {m_x0, m_z0, m_x1, m_z1}; } // voxels, max exclusive

private:
    static constexpr i32 kStep = 4; // voxels between two points of the grid
    [[nodiscard]] f64 Compute(f64 x, f64 z) const; // meters
    [[nodiscard]] f32 Grid(i32 gx, i32 gz) const;
    [[nodiscard]] f64 Between(const std::vector<f32>& grid, i32 x, i32 z) const;

    HillsSettings m_settings;
    struct Level {
        f64 x, z, radius, height;
    };
    std::vector<Level> m_clearings;
    i32 m_x0, m_z0, m_x1, m_z1; // voxels
    i32 m_width, m_depth;       // points of the grid
    std::vector<f32> m_heights; // voxels
    std::vector<f32> m_slopes;  // rise per length
};

} // namespace nova::voxel
