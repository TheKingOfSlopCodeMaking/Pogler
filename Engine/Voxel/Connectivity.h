#pragma once

#include <array>
#include <functional>
#include <span>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Coordinates.h"
#include "Voxel/Voxel.h"

namespace nova::voxel {

class VoxelWorld;

// A group of solid voxels that no longer connects to anything that holds it up.
struct DetachedCluster {
    VoxelCoord min;                   // world voxel coordinate of the bounding box corner
    std::array<i32, 3> size{};        // bounding box size in voxels
    std::vector<MaterialId> materials; // dense, XZY order; air where the box is not part of the cluster
    u64 voxelCount = 0;

    [[nodiscard]] size_t Index(i32 x, i32 y, i32 z) const {
        return static_cast<size_t>(x + size[0] * (z + size[2] * y));
    }
};

struct ConnectivitySettings {
    // A component larger than this is considered anchored (big masses are ground). Also bounds
    // the work done per search.
    u64 maxClusterVoxels = 150'000;
    // Voxels below this y are ground.
    i32 groundY = -48;
};

// Exposed solid voxels (at least one face touching air) whose centers lie within `radius`
// voxels of `center` (voxel space): the seeds for a structural check after damage there. Every
// piece that damage can cut off has such a surface (fragments left inside the blast, the cut face
// of a wall), while the interior of solid ground is skipped, which keeps the search small.
[[nodiscard]] std::vector<VoxelCoord> CollectExposedSolidInSphere(const VoxelWorld& world, const std::array<f64, 3>& center,
                                                           f64 radius);

// Returns false for chunks whose content is unknown (not generated / streamed out). Reaching such
// a chunk counts as anchored: we cannot know what holds the structure up there.
using ChunkKnownFunction = std::function<bool(ChunkCoord)>;

// Structural integrity check: starting from `seeds` (typically solid voxels around a freshly
// destroyed region), flood-fills 6-connected solid voxels and returns every component that is
// NOT anchored. A component is anchored if it reaches ground (y < groundY), a completely solid
// chunk (bedrock / untouched terrain mass), an unknown chunk, or exceeds maxClusterVoxels.
// Read-only: the caller removes the clusters from the world.
[[nodiscard]] std::vector<DetachedCluster> FindDetachedClusters(const VoxelWorld& world,
                                                                std::span<const VoxelCoord> seeds,
                                                                const ConnectivitySettings& settings,
                                                                const ChunkKnownFunction& isChunkKnown);

} // namespace nova::voxel
