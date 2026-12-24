#include "Water/WaterMesher.h"

#include <algorithm>
#include <cmath>
#include <span>

#include "Voxel/Chunk.h"
#include "Water/WaterSimulation.h"

namespace nova::water {
namespace {

using voxel::kChunkEdge;
using Span = WaterSimulation::Span;

constexpr f32 kVisibleDepth = 0.02f;
constexpr f32 kSmoothStep = 3.0f; // surfaces further apart than this are separate (a fall between them)

u32 PackSigned(f32 v) { return static_cast<u32>(static_cast<i32>(std::lround(std::clamp(v, -1.0f, 1.0f) * 127.0f))) & 0xFFu; }

u32 PackLook(f32 nx, f32 nz, f32 depth, f32 foam, u32 kind) {
    return PackSigned(nx) | (PackSigned(nz) << 8) | (static_cast<u32>(std::clamp(depth / 16.0f, 0.0f, 1.0f) * 127.0f) << 16) |
           (static_cast<u32>(std::clamp(foam, 0.0f, 1.0f) * 127.0f) << 23) | (kind << 30);
}

struct Corner {
    f32 height = 0.0f;
    f32 slopeX = 0.0f, slopeZ = 0.0f;
    f32 foam = 0.0f;
    f32 depth = 0.0f;
};

} // namespace

void MeshWaterTile(const WaterSimulation& water, voxel::ChunkCoord column, const std::vector<u32>& droplets, u32 maxQuads,
                   WaterMeshData& out) {
    out.vertices.clear();
    out.boundsMin = {1e30f, 1e30f, 1e30f};
    out.boundsMax = {-1e30f, -1e30f, -1e30f};
    auto grow = [&](f32 x, f32 y, f32 z, f32 r) {
        const std::array<f32, 3> p{x, y, z};
        for (size_t a = 0; a < 3; ++a) {
            out.boundsMin[a] = std::min(out.boundsMin[a], p[a] - r);
            out.boundsMax[a] = std::max(out.boundsMax[a], p[a] + r);
        }
    };
    auto add = [&](f32 x, f32 y, f32 z, u32 packed) {
        out.vertices.push_back({x, y, z, packed});
        grow(x, y, z, 0.0f);
    };

    // The spans of every column of the tile and of a one-column border.
    constexpr i32 kEdge = kChunkEdge + 2;
    std::array<std::span<const Span>, static_cast<size_t>(kEdge) * kEdge> columns;
    bool wet = false;
    for (i32 tz = -1; tz <= 1; ++tz) {
        for (i32 tx = -1; tx <= 1; ++tx) {
            const auto* tile = water.FindTile({column.x + tx, 0, column.z + tz});
            if (!tile || tile->spans.empty()) {
                continue;
            }
            wet = wet || (tx == 0 && tz == 0 && tile->wet);
            for (i32 z = std::max(-1, tz * kChunkEdge); z < std::min(kChunkEdge + 1, (tz + 1) * kChunkEdge); ++z) {
                for (i32 x = std::max(-1, tx * kChunkEdge); x < std::min(kChunkEdge + 1, (tx + 1) * kChunkEdge); ++x) {
                    const size_t c = static_cast<size_t>((x - tx * kChunkEdge) + kChunkEdge * (z - tz * kChunkEdge));
                    columns[static_cast<size_t>((x + 1) + kEdge * (z + 1))] =
                        std::span<const Span>(tile->spans).subspan(tile->start[c], tile->start[c + 1] - tile->start[c]);
                }
            }
        }
    }

    // The span of a neighbouring column that `s` opens into at its surface (the lowest one touching
    // the water if there are several), or null = wall.
    auto beside = [&](const Span& s, i32 x, i32 z) -> const Span* {
        const f32 top = s.Top();
        const Span* found = nullptr;
        for (const Span& n : columns[static_cast<size_t>((x + 1) + kEdge * (z + 1))]) {
            if (n.floor < top && n.ceiling > s.base) {
                found = &n;
                if (n.ceiling >= top) {
                    break;
                }
            }
        }
        return found;
    };

    auto cornerOf = [&](const Span& s, i32 x, i32 z, i32 sx, i32 sz) {
        // The 2 x 2 columns around the corner: [0] this one, [1] beside in x, [2] beside in z, [3] across.
        std::array<const Span*, 4> around{&s, beside(s, x + sx, z), beside(s, x, z + sz), nullptr};
        if (around[1] || around[2]) {
            around[3] = beside(s, x + sx, z + sz);
        }
        const f32 top = s.Top();
        f32 lo = top, hi = top; // the heights that belong together, whichever of them we start from
        for (int pass = 0; pass < 3; ++pass) {
            for (const Span* n : around) {
                if (n && n->depth > kVisibleDepth && n->Top() > lo - kSmoothStep && n->Top() < hi + kSmoothStep) {
                    lo = std::min(lo, n->Top());
                    hi = std::max(hi, n->Top());
                }
            }
        }
        Corner corner;
        f32 count = 0.0f;
        f32 sideX = 0.0f, sideZ = 0.0f, nX = 0.0f, nZ = 0.0f, ownX = 0.0f, ownZ = 0.0f, oX = 0.0f, oZ = 0.0f;
        bool front = false; // the edge of a puddle on level ground
        for (size_t i = 0; i < around.size(); ++i) {
            const Span* n = around[i];
            if (!n) {
                continue;
            }
            const f32 t = n->Top();
            if (n->depth <= kVisibleDepth) {
                front = front || (n->floor > s.base - 1.0f && !s.Airborne());
                continue;
            }
            if (t < lo || t > hi) {
                continue;
            }
            corner.height += t;
            corner.foam += n->foam;
            corner.depth += std::min(n->depth, 32.0f);
            count += 1.0f;
            ((i & 1) ? sideX : ownX) += t;
            ((i & 1) ? nX : oX) += 1.0f;
            ((i & 2) ? sideZ : ownZ) += t;
            ((i & 2) ? nZ : oZ) += 1.0f;
        }
        corner.height /= count;
        corner.foam /= count;
        corner.depth /= count;
        if (nX > 0.0f) corner.slopeX = (sideX / nX - ownX / oX) * static_cast<f32>(sx);
        if (nZ > 0.0f) corner.slopeZ = (sideZ / nZ - ownZ / oZ) * static_cast<f32>(sz);
        if (front) {
            corner.height = std::min(corner.height, s.base + 0.25f * (corner.height - s.base));
            corner.depth *= 0.25f;
        }
        corner.height = std::min(corner.height, s.ceiling);
        return corner;
    };

    for (i32 z = 0; z < kChunkEdge && wet; ++z) {
        for (i32 x = 0; x < kChunkEdge; ++x) {
            for (const Span& s : columns[static_cast<size_t>((x + 1) + kEdge * (z + 1))]) {
                if (s.depth <= kVisibleDepth || s.river || out.QuadCount() + 6 > maxQuads) { // the river draws itself
                    continue;
                }
                const f32 x0 = static_cast<f32>(x), x1 = x0 + 1.0f, z0 = static_cast<f32>(z), z1 = z0 + 1.0f;
                const std::array<Corner, 4> corners{cornerOf(s, x, z, -1, -1), cornerOf(s, x, z, -1, 1), cornerOf(s, x, z, 1, 1),
                                                    cornerOf(s, x, z, 1, -1)};
                const std::array<f32, 4> px{x0, x0, x1, x1}, pz{z0, z1, z1, z0};
                if (s.Top() < s.ceiling) {
                    for (size_t i = 0; i < 4; ++i) {
                        const Corner& c = corners[i];
                        const f32 length = std::sqrt(1.0f + c.slopeX * c.slopeX + c.slopeZ * c.slopeZ);
                        add(px[i], c.height, pz[i], PackLook(-c.slopeX / length, -c.slopeZ / length, c.depth, c.foam, 0));
                    }
                }
                // Sides, where the water stands higher than what is next to it.
                struct Side {
                    i32 dx, dz;
                    size_t first, second; // corners
                };
                constexpr std::array<Side, 4> kSides{{{-1, 0, 0, 1}, {0, 1, 1, 2}, {1, 0, 2, 3}, {0, -1, 3, 0}}};
                for (const Side& side : kSides) {
                    const Span* n = beside(s, x + side.dx, z + side.dz);
                    if (!n) {
                        continue; // a wall
                    }
                    const bool nWet = n->depth > kVisibleDepth;
                    if (nWet && n->Top() > s.Top() - kSmoothStep && n->base <= s.base + 0.5f) {
                        continue; // one surface
                    }
                    const f32 bottom = std::max(nWet ? n->Top() : n->floor, s.base);
                    const f32 a = corners[side.first].height, b = corners[side.second].height;
                    if (std::max(a, b) - bottom < 0.02f) {
                        continue;
                    }
                    const u32 look = PackLook(static_cast<f32>(side.dx), static_cast<f32>(side.dz), s.depth, s.foam, 1);
                    add(px[side.first], bottom, pz[side.first], look);
                    add(px[side.first], std::max(a, bottom), pz[side.first], look);
                    add(px[side.second], std::max(b, bottom), pz[side.second], look);
                    add(px[side.second], bottom, pz[side.second], look);
                }
                if (s.Airborne()) {
                    const u32 look = PackLook(0.0f, 0.0f, s.depth, s.foam, 1);
                    add(x0, s.base, z0, look);
                    add(x1, s.base, z0, look);
                    add(x1, s.base, z1, look);
                    add(x0, s.base, z1, look);
                }
            }
        }
    }

    const voxel::VoxelCoord origin = voxel::ChunkOrigin(column);
    for (const u32 index : droplets) {
        if (out.QuadCount() >= maxQuads) {
            break;
        }
        const WaterSimulation::Parcel& p = water.Parcels()[index];
        const f32 x = p.position[0] - static_cast<f32>(origin.x), z = p.position[2] - static_cast<f32>(origin.z);
        const f32 radius = std::clamp(0.95f * std::cbrt(p.volume), 0.5f, 7.0f);
        const u32 size = static_cast<u32>(radius * 32.0f) << 8;
        for (u32 corner = 0; corner < 4; ++corner) {
            out.vertices.push_back({x, p.position[1], z, corner | size | (2u << 30)});
        }
        grow(x, p.position[1], z, radius);
    }
    if (out.vertices.empty()) {
        out.boundsMin = out.boundsMax = {0, 0, 0};
    }
}

} // namespace nova::water
