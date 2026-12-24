#include "Voxel/Connectivity.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>

#include "Voxel/Chunk.h"
#include "Voxel/VoxelWorld.h"

namespace nova::voxel {
namespace {

constexpr std::array<std::array<i32, 3>, 6> kSteps = {{{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}};

// Per-chunk component labels (0 = not visited), allocated only for chunks the search touches.
// 32-bit: a single check can start tens of thousands of searches (one per unvisited seed).
class Labels {
public:
    u32& At(VoxelCoord v) {
        auto& chunk = m_chunks[ChunkOf(v)];
        if (chunk.empty()) {
            chunk.assign(static_cast<size_t>(kChunkVolume), 0);
        }
        const LocalCoord l = LocalOf(v);
        return chunk[Chunk::Index(l.x, l.y, l.z)];
    }

private:
    std::unordered_map<ChunkCoord, std::vector<u32>, ChunkCoordHash> m_chunks;
};

} // namespace

std::vector<VoxelCoord> CollectExposedSolidInSphere(const VoxelWorld& world, const std::array<f64, 3>& center,
                                                    f64 radius) {
    std::vector<VoxelCoord> seeds;
    const VoxelCoord min{static_cast<i32>(std::floor(center[0] - radius)), static_cast<i32>(std::floor(center[1] - radius)),
                         static_cast<i32>(std::floor(center[2] - radius))};
    const VoxelCoord max{static_cast<i32>(std::floor(center[0] + radius)) + 1,
                         static_cast<i32>(std::floor(center[1] + radius)) + 1,
                         static_cast<i32>(std::floor(center[2] + radius)) + 1};
    const ChunkCoord c0 = ChunkOf(min);
    const ChunkCoord c1 = ChunkOf({max.x - 1, max.y - 1, max.z - 1});
    const f64 r2 = radius * radius;
    for (i32 cy = c0.y; cy <= c1.y; ++cy) {
        for (i32 cz = c0.z; cz <= c1.z; ++cz) {
            for (i32 cx = c0.x; cx <= c1.x; ++cx) {
                const Chunk* chunk = world.FindChunk({cx, cy, cz});
                if (!chunk) {
                    continue;
                }
                const VoxelCoord o = ChunkOrigin({cx, cy, cz});
                for (i32 y = std::max(min.y - o.y, 0); y < std::min(max.y - o.y, kChunkEdge); ++y) {
                    for (i32 z = std::max(min.z - o.z, 0); z < std::min(max.z - o.z, kChunkEdge); ++z) {
                        for (i32 x = std::max(min.x - o.x, 0); x < std::min(max.x - o.x, kChunkEdge); ++x) {
                            const f64 dx = o.x + x + 0.5 - center[0];
                            const f64 dy = o.y + y + 0.5 - center[1];
                            const f64 dz = o.z + z + 0.5 - center[2];
                            if (dx * dx + dy * dy + dz * dz >= r2 || !chunk->Get(x, y, z).IsSolid()) {
                                continue;
                            }
                            bool exposed = false;
                            for (const auto& s : kSteps) {
                                const i32 nx = x + s[0], ny = y + s[1], nz = z + s[2];
                                const Voxel n = Chunk::InBounds(nx, ny, nz)
                                                    ? chunk->Get(nx, ny, nz)
                                                    : world.GetVoxel({o.x + nx, o.y + ny, o.z + nz});
                                if (!n.IsSolid()) {
                                    exposed = true;
                                    break;
                                }
                            }
                            if (exposed) {
                                seeds.push_back({o.x + x, o.y + y, o.z + z});
                            }
                        }
                    }
                }
            }
        }
    }
    return seeds;
}

std::vector<DetachedCluster> FindDetachedClusters(const VoxelWorld& world, std::span<const VoxelCoord> seeds,
                                                  const ConnectivitySettings& settings,
                                                  const ChunkKnownFunction& isChunkKnown) {
    std::vector<DetachedCluster> clusters;
    Labels labels;
    u32 nextLabel = 1;

    // Chunk lookups are cached: a flood fill stays in few chunks for long stretches.
    ChunkCoord cachedCoord{};
    const Chunk* cachedChunk = nullptr;
    bool cachedKnown = false;
    bool cacheValid = false;
    auto lookup = [&](VoxelCoord v, bool& known) -> Voxel {
        const ChunkCoord c = ChunkOf(v);
        if (!cacheValid || !(c == cachedCoord)) {
            cachedCoord = c;
            cachedChunk = world.FindChunk(c);
            cachedKnown = isChunkKnown ? isChunkKnown(c) : true;
            cacheValid = true;
        }
        known = cachedKnown;
        return cachedChunk ? cachedChunk->Get(LocalOf(v)) : kAir;
    };
    auto inSolidChunk = [&](VoxelCoord v) {
        const Chunk* chunk = world.FindChunk(ChunkOf(v));
        return chunk && chunk->IsUniform() && chunk->SolidCount() == static_cast<u32>(kChunkVolume);
    };

    std::vector<VoxelCoord> queue;
    std::vector<VoxelCoord> members;
    for (const VoxelCoord& seed : seeds) {
        bool known = false;
        if (!lookup(seed, known).IsSolid() || !known || labels.At(seed) != 0) {
            continue;
        }
        const u32 label = nextLabel++;

        queue.assign(1, seed);
        members.clear();
        labels.At(seed) = label;
        bool anchored = false;
        while (!queue.empty() && !anchored) {
            const VoxelCoord v = queue.back();
            queue.pop_back();
            members.push_back(v);
            if (v.y < settings.groundY || members.size() > settings.maxClusterVoxels || inSolidChunk(v)) {
                anchored = true;
                break;
            }
            for (const auto& s : kSteps) {
                const VoxelCoord n{v.x + s[0], v.y + s[1], v.z + s[2]};
                bool neighborKnown = false;
                const Voxel value = lookup(n, neighborKnown);
                if (!neighborKnown) {
                    anchored = true; // supported by something we cannot see
                    break;
                }
                if (!value.IsSolid()) {
                    continue;
                }
                u32& l = labels.At(n);
                if (l == label) {
                    continue;
                }
                if (l != 0) {
                    anchored = true; // touches an earlier component, which was anchored
                    break;
                }
                l = label;
                queue.push_back(n);
            }
        }
        if (anchored) {
            continue;
        }

        DetachedCluster cluster;
        VoxelCoord lo{std::numeric_limits<i32>::max(), std::numeric_limits<i32>::max(), std::numeric_limits<i32>::max()};
        VoxelCoord hi{std::numeric_limits<i32>::min(), std::numeric_limits<i32>::min(), std::numeric_limits<i32>::min()};
        for (const VoxelCoord& m : members) {
            lo = {std::min(lo.x, m.x), std::min(lo.y, m.y), std::min(lo.z, m.z)};
            hi = {std::max(hi.x, m.x), std::max(hi.y, m.y), std::max(hi.z, m.z)};
        }
        cluster.min = lo;
        cluster.size = {hi.x - lo.x + 1, hi.y - lo.y + 1, hi.z - lo.z + 1};
        cluster.materials.assign(static_cast<size_t>(cluster.size[0]) * cluster.size[1] * cluster.size[2], kAirMaterial);
        for (const VoxelCoord& m : members) {
            bool k = false;
            cluster.materials[cluster.Index(m.x - lo.x, m.y - lo.y, m.z - lo.z)] = lookup(m, k).material;
        }
        cluster.voxelCount = members.size();
        clusters.push_back(std::move(cluster));
    }
    return clusters;
}

} // namespace nova::voxel
