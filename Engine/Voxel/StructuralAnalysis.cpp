#include "Voxel/StructuralAnalysis.h"

#include <algorithm>
#include <map>
#include <limits>
#include <unordered_map>

#include "Voxel/Materials.h"
#include "Voxel/VoxelWorld.h"

namespace nova::voxel {
namespace {

struct VoxelCoordHash {
    size_t operator()(const VoxelCoord& v) const noexcept {
        u64 h = static_cast<u64>(static_cast<u32>(v.x)) * 0x9E3779B97F4A7C15ull;
        h ^= static_cast<u64>(static_cast<u32>(v.y)) * 0xC2B2AE3D27D4EB4Full + (h << 6) + (h >> 2);
        h ^= static_cast<u64>(static_cast<u32>(v.z)) * 0x165667B19E3779F9ull + (h << 6) + (h >> 2);
        return static_cast<size_t>(h);
    }
};

constexpr std::array<std::array<i32, 3>, 6> kSteps = {{{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}}};
constexpr u32 kUnreached = std::numeric_limits<u32>::max();

struct Node {
    MaterialId material;
    u32 span = kUnreached;
};

} // namespace

std::vector<DetachedCluster> FindOverstressedParts(const VoxelWorld& world, std::span<const VoxelCoord> seeds,
                                                   const MaterialRegistry& materials, const StressSettings& settings,
                                                   const ChunkKnownFunction& isChunkKnown) {
    auto isGround = [&](MaterialId m) {
        const MaterialDesc* d = materials.Find(m);
        return d == nullptr || d->ground; // unknown materials: treat as ground (never break them)
    };
    auto maxSpan = [&](MaterialId m) {
        const MaterialDesc* d = materials.Find(m);
        return d ? d->maxSpanVoxels : 0.0f;
    };
    auto known = [&](VoxelCoord v) { return isChunkKnown ? isChunkKnown(ChunkOf(v)) : true; };

    // 1. Collect the structure(s) touched by the damage: structural voxels connected to seeds.
    std::unordered_map<VoxelCoord, Node, VoxelCoordHash> structure;
    std::vector<VoxelCoord> stack;
    for (const VoxelCoord& seed : seeds) {
        const Voxel v = world.GetVoxel(seed);
        if (!v.IsSolid() || isGround(v.material) || structure.contains(seed)) {
            continue;
        }
        structure.emplace(seed, Node{v.material});
        stack.push_back(seed);
        while (!stack.empty()) {
            const VoxelCoord c = stack.back();
            stack.pop_back();
            for (const auto& s : kSteps) {
                const VoxelCoord n{c.x + s[0], c.y + s[1], c.z + s[2]};
                if (structure.contains(n) || !known(n)) {
                    continue;
                }
                const Voxel nv = world.GetVoxel(n);
                if (nv.IsSolid() && !isGround(nv.material)) {
                    structure.emplace(n, Node{nv.material});
                    stack.push_back(n);
                }
            }
            if (structure.size() > settings.maxStructureVoxels) {
                return {}; // too big to analyse within budget: leave it standing
            }
        }
    }
    if (structure.empty()) {
        return {};
    }

    // 2. Supports: structural voxels touching natural ground, unknown chunks or the band bottom.
    std::map<u32, std::vector<VoxelCoord>> open; // by span
    for (auto& [c, node] : structure) {
        bool supported = c.y < settings.groundY;
        for (const auto& s : kSteps) {
            if (supported) {
                break;
            }
            const VoxelCoord n{c.x + s[0], c.y + s[1], c.z + s[2]};
            if (!known(n)) {
                supported = true;
                break;
            }
            const Voxel nv = world.GetVoxel(n);
            supported = nv.IsSolid() && isGround(nv.material);
        }
        if (supported) {
            node.span = 0;
            open[0].push_back(c);
        }
    }

    // 3. Shortest reach first: standing on something keeps the span, horizontal steps add one,
    //    hanging adds one (materials that span far) or two. A voxel that is already overstressed
    //    carries nothing, so the search does not pass through it.
    while (!open.empty()) {
        const u32 span = open.begin()->first;
        std::vector<VoxelCoord>& nearest = open.begin()->second;
        if (nearest.empty()) {
            open.erase(open.begin());
            continue;
        }
        const VoxelCoord c = nearest.back();
        nearest.pop_back();
        const Node& node = structure.at(c);
        if (node.span != span || static_cast<f32>(span) > maxSpan(node.material)) {
            continue;
        }
        for (const auto& s : kSteps) {
            const VoxelCoord n{c.x + s[0], c.y + s[1], c.z + s[2]};
            const auto it = structure.find(n);
            if (it == structure.end()) {
                continue;
            }
            const u32 hanging = maxSpan(it->second.material) >= 128.0f ? 1u : 2u;
            const u32 candidate = span + (s[1] == 0 ? 1u : s[1] > 0 ? 0u : hanging);
            if (candidate < it->second.span) {
                it->second.span = candidate;
                open[candidate].push_back(n);
            }
        }
    }

    // 4. Overstressed voxels, grouped into connected clusters.
    std::unordered_map<VoxelCoord, bool, VoxelCoordHash> broken; // value: already clustered
    for (const auto& [c, node] : structure) {
        if (node.span == kUnreached || static_cast<f32>(node.span) > maxSpan(node.material)) {
            broken.emplace(c, false);
        }
    }

    std::vector<DetachedCluster> clusters;
    std::vector<VoxelCoord> members;
    for (auto& [start, clustered] : broken) {
        if (clustered) {
            continue;
        }
        clustered = true;
        members.assign(1, start);
        stack.assign(1, start);
        while (!stack.empty()) {
            const VoxelCoord c = stack.back();
            stack.pop_back();
            for (const auto& s : kSteps) {
                const VoxelCoord n{c.x + s[0], c.y + s[1], c.z + s[2]};
                const auto it = broken.find(n);
                if (it != broken.end() && !it->second) {
                    it->second = true;
                    members.push_back(n);
                    stack.push_back(n);
                }
            }
        }

        DetachedCluster cluster;
        VoxelCoord lo = members.front();
        VoxelCoord hi = members.front();
        for (const VoxelCoord& m : members) {
            lo = {std::min(lo.x, m.x), std::min(lo.y, m.y), std::min(lo.z, m.z)};
            hi = {std::max(hi.x, m.x), std::max(hi.y, m.y), std::max(hi.z, m.z)};
        }
        cluster.min = lo;
        cluster.size = {hi.x - lo.x + 1, hi.y - lo.y + 1, hi.z - lo.z + 1};
        cluster.materials.assign(static_cast<size_t>(cluster.size[0]) * cluster.size[1] * cluster.size[2], kAirMaterial);
        for (const VoxelCoord& m : members) {
            cluster.materials[cluster.Index(m.x - lo.x, m.y - lo.y, m.z - lo.z)] = structure.at(m).material;
        }
        cluster.voxelCount = members.size();
        clusters.push_back(std::move(cluster));
    }
    return clusters;
}

} // namespace nova::voxel
