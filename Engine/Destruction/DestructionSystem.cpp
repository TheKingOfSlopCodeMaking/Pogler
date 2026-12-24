#include "Destruction/DestructionSystem.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <map>
#include <tuple>
#include <utility>

#include "Core/Time.h"
#include "Voxel/VoxelWorld.h"

namespace nova::destruction {
namespace {

// Deterministic per-voxel value in [0, 1) (SplitMix64 finalizer over the coordinates).
f32 Hash01(voxel::VoxelCoord v) {
    u64 h = static_cast<u64>(static_cast<u32>(v.x)) * 0x9E3779B97F4A7C15ull ^
            static_cast<u64>(static_cast<u32>(v.y)) * 0xC2B2AE3D27D4EB4Full ^
            static_cast<u64>(static_cast<u32>(v.z)) * 0x165667B19E3779F9ull;
    h = (h ^ (h >> 30)) * 0xBF58476D1CE4E5B9ull;
    h = (h ^ (h >> 27)) * 0x94D049BB133111EBull;
    h ^= h >> 31;
    return static_cast<f32>(h >> 40) / static_cast<f32>(1u << 24);
}

struct Bounds {
    voxel::VoxelCoord min;
    voxel::VoxelCoord max; // exclusive
};

Bounds SphereBounds(const voxel::VoxelSpacePoint& c, f32 r) {
    auto lo = [&](int a) { return static_cast<i32>(std::floor(c[a] - r)); };
    auto hi = [&](int a) { return static_cast<i32>(std::floor(c[a] + r)) + 1; };
    return {{lo(0), lo(1), lo(2)}, {hi(0), hi(1), hi(2)}};
}

f64 DistanceToVoxelCenter(const voxel::VoxelSpacePoint& c, voxel::VoxelCoord v) {
    const f64 dx = static_cast<f64>(v.x) + 0.5 - c[0];
    const f64 dy = static_cast<f64>(v.y) + 0.5 - c[1];
    const f64 dz = static_cast<f64>(v.z) + 0.5 - c[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

} // namespace

const char* ToString(DestructionKind kind) {
    switch (kind) {
    case DestructionKind::Explosion: return "explosion";
    case DestructionKind::Cut: return "cut";
    case DestructionKind::Impact: return "impact";
    case DestructionKind::Build: return "build";
    }
    return "unknown";
}

static f32 JitterOf(DestructionKind kind) {
    return kind == DestructionKind::Cut ? 0.02f : 0.08f;
}

f32 VoxelDamage(DestructionKind kind, f32 power, f64 distance, f64 radius, voxel::VoxelCoord v) {
    const bool cut = kind == DestructionKind::Cut;
    const f32 jitter = JitterOf(kind);
    const f64 attenuation = cut ? 1.0 : 1.0 - (distance / radius) * (distance / radius);
    return static_cast<f32>(static_cast<f64>(power) * attenuation) + (Hash01(v) - 0.5f) * 2.0f * jitter;
}

DestructionSystem::DestructionSystem(voxel::VoxelWorld& world, const voxel::MaterialRegistry& materials)
    : m_world(world) {
    RefreshMaterials(materials);
}

void DestructionSystem::RefreshMaterials(const voxel::MaterialRegistry& materials) {
    m_strength.clear();
    for (const voxel::MaterialDesc& m : materials.All()) {
        m_strength.push_back(std::clamp(m.strength, 0.0f, 1.0f));
    }
}

f32 DestructionSystem::StrengthOf(voxel::MaterialId id) const {
    return id < m_strength.size() ? m_strength[id] : 1.0f; // unknown materials are indestructible
}

DestructionEvent DestructionSystem::Explode(const voxel::VoxelSpacePoint& center, f32 radiusVoxels, f32 power) {
    return Remove(DestructionKind::Explosion, center, radiusVoxels, power);
}

DestructionEvent DestructionSystem::Strike(const voxel::VoxelSpacePoint& center, const voxel::VoxelSpacePoint& direction,
                                           f32 radiusVoxels, f32 power) {
    return Remove(DestructionKind::Explosion, center, radiusVoxels, power, direction);
}

std::optional<DestructionEvent> DestructionSystem::Break(std::vector<voxel::VoxelCoord> voxels, const std::array<f32, 3>& motion) {
    if (voxels.empty()) {
        return std::nullopt;
    }
    Stopwatch clock;
    std::ranges::sort(voxels, [](const voxel::VoxelCoord& a, const voxel::VoxelCoord& b) {
        const voxel::ChunkCoord ca = voxel::ChunkOf(a), cb = voxel::ChunkOf(b);
        return std::tie(ca.y, ca.z, ca.x) < std::tie(cb.y, cb.z, cb.x);
    });
    voxel::VoxelCoord lo = voxels.front(), hi = lo;
    for (const voxel::VoxelCoord& v : voxels) {
        lo = {std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z)};
        hi = {std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z)};
    }
    auto grid = std::make_shared<voxel::DetachedCluster>();
    grid->min = lo;
    grid->size = {hi.x - lo.x + 1, hi.y - lo.y + 1, hi.z - lo.z + 1};
    grid->materials.assign(static_cast<size_t>(grid->size[0]) * static_cast<size_t>(grid->size[1]) * static_cast<size_t>(grid->size[2]),
                           voxel::kAirMaterial);
    std::map<voxel::MaterialId, u64> byMaterial;
    m_world.ClearVoxels(voxels, [&](voxel::ChunkCoord coord, std::vector<voxel::MaterialId>&& taken, u32 count) {
        const voxel::VoxelCoord o = voxel::ChunkOrigin(coord);
        for (size_t i = 0; i < taken.size() && count > 0; ++i) {
            if (taken[i] != voxel::kAirMaterial) {
                const i32 at = static_cast<i32>(i), edge = voxel::kChunkEdge;
                const voxel::VoxelCoord v{o.x + at % edge, o.y + at / (edge * edge), o.z + at / edge % edge};
                grid->materials[grid->Index(v.x - lo.x, v.y - lo.y, v.z - lo.z)] = taken[i];
                ++byMaterial[taken[i]];
                ++grid->voxelCount;
            }
        }
    });
    if (grid->voxelCount == 0) {
        return std::nullopt;
    }
    DestructionEvent event;
    event.id = m_nextId++;
    event.kind = DestructionKind::Impact;
    event.center = {0.5 * (lo.x + hi.x + 1), 0.5 * (lo.y + hi.y + 1), 0.5 * (lo.z + hi.z + 1)};
    event.radius = 0.5f * std::sqrt(static_cast<f32>(grid->size[0] * grid->size[0] + grid->size[1] * grid->size[1] + grid->size[2] * grid->size[2]));
    event.voxelsChanged = grid->voxelCount;
    event.removedByMaterial.assign(byMaterial.begin(), byMaterial.end());
    event.removed = std::move(grid);
    event.motion = motion;
    event.milliseconds = clock.Elapsed() * 1000.0;
    m_totalRemoved += event.voxelsChanged;
    m_events.push_back(event);
    return event;
}

DestructionEvent DestructionSystem::Cut(const voxel::VoxelSpacePoint& center, f32 radiusVoxels, f32 power) {
    return Remove(DestructionKind::Cut, center, radiusVoxels, power);
}

std::optional<DestructionEvent> DestructionSystem::Impact(const voxel::VoxelSpacePoint& center, f32 energy) {
    // 50 kJ (four tonnes at 5 m/s) digs a hole of 20 cm radius; under about 400 J nothing gives way.
    const f32 radius = std::min(8.0f * std::cbrt(std::max(energy, 0.0f) / 50'000.0f), 20.0f);
    if (radius < 1.6f) {
        return std::nullopt;
    }
    const f32 power = std::clamp(0.3f + 0.12f * std::log2(energy / 1000.0f), 0.2f, 1.0f);
    return Remove(DestructionKind::Impact, center, radius, power);
}

DestructionEvent DestructionSystem::Remove(DestructionKind kind, const voxel::VoxelSpacePoint& center, f32 radius,
                                           f32 power, const std::optional<voxel::VoxelSpacePoint>& strike) {
    Stopwatch clock;
    DestructionEvent event;
    event.strike = strike;
    event.id = m_nextId++;
    event.kind = kind;
    event.center = center;
    event.radius = radius;
    event.power = power;
    if (radius <= 0.0f) {
        m_events.push_back(event);
        return event;
    }

    // Chunk by chunk, all at the same time: a big explosion reaches millions of voxels.
    const Bounds b = SphereBounds(center, radius);
    const f64 r = static_cast<f64>(radius);
    const f64 r2 = r * r;
    std::vector<voxel::ChunkCoord> coords;
    const voxel::ChunkCoord c0 = voxel::ChunkOf(b.min), c1 = voxel::ChunkOf({b.max.x - 1, b.max.y - 1, b.max.z - 1});
    for (i32 y = c0.y; y <= c1.y; ++y) {
        for (i32 z = c0.z; z <= c1.z; ++z) {
            for (i32 x = c0.x; x <= c1.x; ++x) {
                const voxel::VoxelCoord o = voxel::ChunkOrigin({x, y, z});
                f64 d2 = 0.0; // from the center to the chunk
                for (const auto& [low, at] : {std::pair{o.x, center[0]}, std::pair{o.y, center[1]}, std::pair{o.z, center[2]}}) {
                    const f64 d = std::max({static_cast<f64>(low) - at, at - static_cast<f64>(low + voxel::kChunkEdge), 0.0});
                    d2 += d * d;
                }
                if (d2 < r2 && m_world.FindChunk({x, y, z})) {
                    coords.push_back({x, y, z});
                }
            }
        }
    }
    struct Part {
        std::shared_ptr<const voxel::Chunk> before;
        std::vector<u32> gone; // rows along X: a bit for each voxel taken
        std::map<voxel::MaterialId, u64> byMaterial;
        u64 resisted = 0;
    };
    auto shared = std::make_shared<std::vector<Part>>(coords.size());
    std::vector<Part>& parts = *shared;
    for (size_t i = 0; i < coords.size(); ++i) {
        parts[i].before = m_world.ShareChunk(coords[i]);
    }
    const f64 jitter = static_cast<f64>(JitterOf(kind)) + 1e-4; // and a little for rounding
    event.voxelsChanged = m_world.EditChunks(coords, false, [&](u32 index, voxel::Chunk& chunk) {
        voxel::VoxelWorld::ChunkEdit edit;
        Part& part = parts[index];
        part.gone.assign(static_cast<size_t>(voxel::kChunkEdge) * voxel::kChunkEdge, 0);
        std::array<u32, 8> counts{}; // of the materials seen last
        std::array<voxel::MaterialId, 8> counted{};
        const auto count = [&](voxel::MaterialId m) {
            const size_t slot = m % counts.size();
            if (counted[slot] != m) {
                if (counts[slot] > 0) {
                    part.byMaterial[counted[slot]] += counts[slot];
                }
                counted[slot] = m;
                counts[slot] = 0;
            }
            ++counts[slot];
        };
        const voxel::VoxelCoord o = voxel::ChunkOrigin(coords[index]);
        std::array<voxel::Voxel, static_cast<size_t>(voxel::kChunkEdge)> row;
        for (i32 y = 0; y < voxel::kChunkEdge; ++y) {
            const f64 dy = static_cast<f64>(o.y + y) + 0.5 - center[1];
            for (i32 z = 0; z < voxel::kChunkEdge; ++z) {
                const f64 dz = static_cast<f64>(o.z + z) + 0.5 - center[2];
                const f64 rest = r2 - dy * dy - dz * dz;
                if (rest <= 0.0) {
                    continue;
                }
                const f64 half = std::sqrt(rest);
                const i32 x0 = std::max(static_cast<i32>(std::floor(center[0] - half)) - 1 - o.x, 0);
                const i32 x1 = std::min(static_cast<i32>(std::ceil(center[0] + half)) + 1 - o.x, voxel::kChunkEdge);
                if (x0 >= x1) {
                    continue;
                }
                chunk.DecodeRow(y, z, row.data());
                u32 gone = 0;
                for (i32 x = x0; x < x1; ++x) {
                    const voxel::Voxel current = row[static_cast<size_t>(x)];
                    if (!current.IsSolid()) {
                        continue;
                    }
                    const f64 dx = static_cast<f64>(o.x + x) + 0.5 - center[0];
                    const f64 d2 = dx * dx + dy * dy + dz * dz;
                    // Most voxels are clearly weaker or stronger than the damage; only the others need the
                    // exact amount.
                    const f64 about = static_cast<f64>(power) * (kind == DestructionKind::Cut ? 1.0 : 1.0 - d2 / r2);
                    const f64 strength = static_cast<f64>(StrengthOf(current.material));
                    if (d2 >= r2 * (1.0 + 1e-9)) {
                        continue;
                    }
                    if (about + jitter < strength) {
                        ++part.resisted;
                        continue;
                    }
                    if (about - jitter <= strength || d2 > r2 * (1.0 - 1e-9)) {
                        const voxel::VoxelCoord v{o.x + x, o.y + y, o.z + z};
                        const f64 d = std::sqrt(d2);
                        if (d >= r) {
                            continue;
                        }
                        if (VoxelDamage(kind, power, d, r, v) <= StrengthOf(current.material)) {
                            ++part.resisted;
                            continue;
                        }
                    }
                    gone |= 1u << x;
                    count(current.material);
                }
                part.gone[static_cast<size_t>(z + voxel::kChunkEdge * y)] = gone;
                chunk.SetRow(y, z, gone, voxel::kAir);
                edit.Note(static_cast<u32>(std::popcount(gone)), y, z, gone);
            }
        }
        for (size_t slot = 0; slot < counts.size(); ++slot) {
            if (counts[slot] > 0) {
                part.byMaterial[counted[slot]] += counts[slot];
            }
        }
        return edit;
    });
    std::map<voxel::MaterialId, u64> removed;
    for (const Part& part : parts) {
        event.voxelsResisted += part.resisted;
        for (const auto& [m, n] : part.byMaterial) {
            removed[m] += n;
        }
    }
    if (event.voxelsChanged > 0) {
        // What was taken, in a grid just large enough for the chunks it came from.
        voxel::VoxelCoord lo = b.max, hi = b.min;
        for (size_t i = 0; i < parts.size(); ++i) {
            if (!parts[i].byMaterial.empty()) {
                const voxel::VoxelCoord o = voxel::ChunkOrigin(coords[i]);
                lo = {std::min(lo.x, o.x), std::min(lo.y, o.y), std::min(lo.z, o.z)};
                hi = {std::max(hi.x, o.x + voxel::kChunkEdge), std::max(hi.y, o.y + voxel::kChunkEdge), std::max(hi.z, o.z + voxel::kChunkEdge)};
            }
        }
        lo = {std::max(lo.x, b.min.x), std::max(lo.y, b.min.y), std::max(lo.z, b.min.z)};
        hi = {std::min(hi.x, b.max.x), std::min(hi.y, b.max.y), std::min(hi.z, b.max.z)};
        auto grid = std::make_shared<voxel::DetachedCluster>();
        grid->min = lo;
        grid->size = {hi.x - lo.x, hi.y - lo.y, hi.z - lo.z};
        grid->voxelCount = event.voxelsChanged;
        event.removed = grid;
        event.copyRemoved = [grid = std::move(grid), shared, coords] {
            grid->materials.assign(static_cast<size_t>(grid->size[0]) * static_cast<size_t>(grid->size[1]) * static_cast<size_t>(grid->size[2]),
                                   voxel::kAirMaterial);
            std::array<voxel::Voxel, static_cast<size_t>(voxel::kChunkEdge)> row;
            for (size_t i = 0; i < coords.size(); ++i) {
                const Part& part = (*shared)[i];
                if (part.byMaterial.empty()) {
                    continue;
                }
                const voxel::VoxelCoord o = voxel::ChunkOrigin(coords[i]);
                for (i32 y = 0; y < voxel::kChunkEdge; ++y) {
                    for (i32 z = 0; z < voxel::kChunkEdge; ++z) {
                        u32 gone = part.gone[static_cast<size_t>(z + voxel::kChunkEdge * y)];
                        if (gone == 0) {
                            continue;
                        }
                        part.before->DecodeRow(y, z, row.data());
                        for (; gone != 0; gone &= gone - 1) {
                            const i32 x = std::countr_zero(gone);
                            grid->materials[grid->Index(o.x + x - grid->min.x, o.y + y - grid->min.y, o.z + z - grid->min.z)] =
                                row[static_cast<size_t>(x)].material;
                        }
                    }
                }
            }
        };
        if (!m_deferCopies) {
            std::exchange(event.copyRemoved, nullptr)();
        }
    }

    event.removedByMaterial.assign(removed.begin(), removed.end());
    m_totalRemoved += event.voxelsChanged;
    event.milliseconds = clock.Elapsed() * 1000.0;
    m_events.push_back(event);
    return event;
}

DestructionEvent DestructionSystem::Build(const voxel::VoxelSpacePoint& center, f32 radiusVoxels,
                                          voxel::MaterialId material) {
    Stopwatch clock;
    DestructionEvent event;
    event.id = m_nextId++;
    event.kind = DestructionKind::Build;
    event.center = center;
    event.radius = radiusVoxels;
    if (radiusVoxels > 0.0f && material != voxel::kAirMaterial) {
        const Bounds b = SphereBounds(center, radiusVoxels);
        const f64 r = static_cast<f64>(radiusVoxels);
        event.voxelsChanged = m_world.EditBox(b.min, b.max, /*visitMissingChunks=*/true,
                                              [&](voxel::VoxelCoord v, voxel::Voxel current) -> voxel::Voxel {
            if (current.IsSolid() || DistanceToVoxelCenter(center, v) >= r) {
                return current;
            }
            return voxel::Voxel{material};
        });
    }
    event.milliseconds = clock.Elapsed() * 1000.0;
    m_events.push_back(event);
    return event;
}

std::vector<DestructionEvent> DestructionSystem::TakeEvents() {
    std::vector<DestructionEvent> events;
    events.swap(m_events);
    return events;
}

} // namespace nova::destruction
