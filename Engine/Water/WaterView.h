#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Chunk.h"
#include "Voxel/Coordinates.h"

namespace nova::water {

// Amounts of water for the outside: kFull = one voxel of water (15.625 ml).
using WaterLevel = u16;
inline constexpr u32 kFull = 4096;

[[nodiscard]] constexpr f64 LitresFromUnits(u64 units) { return static_cast<f64>(units) / kFull * 0.015625; }

// A river or a lake: a rectangle of world columns (voxels, max exclusive) in which the water always
// stands at `level`. It is not simulated and not stored, so its size costs nothing.
struct RiverBox {
    i32 minX = 0, minZ = 0, maxX = 0, maxZ = 0;
    f32 level = 0.0f; // height of the surface, voxels
    [[nodiscard]] bool Contains(i32 x, i32 z) const { return x >= minX && x < maxX && z >= minZ && z < maxZ; }
};

// One body of water in an open vertical run of a voxel column (heights in voxels).
struct ViewSpan {
    f32 floor = 0.0f;
    f32 ceiling = 0.0f;
    f32 base = 0.0f; // underside of the water
    f32 top = 0.0f;  // surface; top <= base = dry
    f32 flowX = 0.0f; // voxels per second
    f32 flowZ = 0.0f;
};

// The water of 32 x 32 columns.
struct ViewTile {
    std::array<u32, voxel::kChunkArea + 1> start{}; // spans of column x + 32 z: [start[i], start[i + 1])
    std::vector<ViewSpan> spans;                    // bottom to top
};

// The water as of the last finished simulation step, for the main thread (buoyancy) while the next
// step runs on a worker. Tiles are immutable and shared; a step replaces the ones it changed.
class WaterView {
public:
    using TilePtr = std::shared_ptr<const ViewTile>;

    // Tiles are addressed by chunk column (y = 0). Null = no water there.
    void Set(voxel::ChunkCoord column, TilePtr tile) {
        if (tile) {
            m_tiles[column] = std::move(tile);
        } else {
            m_tiles.erase(column);
        }
    }

    void SetRiver(const RiverBox& river) { m_river = river; }

    // Height of the surface above or below a point, if there is water in its open run.
    [[nodiscard]] std::optional<f32> SurfaceAt(f64 x, f64 y, f64 z) const {
        if (const ViewSpan* s = Find(x, y, z)) {
            return s->top > s->base ? std::optional(s->top) : std::nullopt;
        }
        return InRiver(x, z) ? std::optional(m_river.level) : std::nullopt;
    }

    [[nodiscard]] const ViewSpan* Find(f64 x, f64 y, f64 z) const {
        const voxel::VoxelCoord v{static_cast<i32>(std::floor(x)), 0, static_cast<i32>(std::floor(z))};
        const auto it = m_tiles.find(voxel::ChunkOf(v));
        if (it == m_tiles.end()) {
            return nullptr;
        }
        const voxel::LocalCoord l = voxel::LocalOf(v);
        const size_t column = static_cast<size_t>(l.x + voxel::kChunkEdge * l.z);
        const ViewTile& tile = *it->second;
        for (u32 i = tile.start[column]; i < tile.start[column + 1]; ++i) {
            if (y >= tile.spans[i].floor && y < tile.spans[i].ceiling) {
                return &tile.spans[i];
            }
        }
        return nullptr;
    }

    // How deep a point (voxel space) is under water: 1 below the surface, 0 above it, with a linear
    // transition over half a voxel around the surface.
    [[nodiscard]] f32 SubmergedFraction(f64 x, f64 y, f64 z) const {
        const ViewSpan* s = m_tiles.empty() ? nullptr : Find(x, y, z);
        f32 top = 0.0f;
        if (s) {
            if (s->top <= s->base || y < s->base) {
                return 0.0f;
            }
            top = s->top;
        } else if (InRiver(x, z)) {
            top = m_river.level;
        } else {
            return 0.0f;
        }
        return static_cast<f32>(std::clamp((top - y) * 2.0 + 0.5, 0.0, 1.0));
    }

    // Horizontal speed of the water at a point, voxels per second.
    [[nodiscard]] std::array<f32, 2> Flow(f64 x, f64 y, f64 z) const {
        const ViewSpan* s = m_tiles.empty() ? nullptr : Find(x, y, z);
        return s ? std::array<f32, 2>{s->flowX, s->flowZ} : std::array<f32, 2>{0.0f, 0.0f};
    }

private:
    [[nodiscard]] bool InRiver(f64 x, f64 z) const {
        return m_river.Contains(static_cast<i32>(std::floor(x)), static_cast<i32>(std::floor(z)));
    }

    std::unordered_map<voxel::ChunkCoord, TilePtr, voxel::ChunkCoordHash> m_tiles;
    RiverBox m_river; // empty = none
};

} // namespace nova::water
