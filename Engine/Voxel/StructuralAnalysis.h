#pragma once

#include <span>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Connectivity.h"
#include "Voxel/Coordinates.h"

namespace nova::voxel {

class MaterialRegistry;
class VoxelWorld;

struct StressSettings {
    // Structures larger than this (in voxels) are not analysed (bounded work per event).
    u64 maxStructureVoxels = 300'000;
    // Voxels below this y count as ground, like in ConnectivitySettings.
    i32 groundY = -48;
};

// Span-based structural stress check, run after damage.
//
// Model: structural voxels (materials with ground == false: brick, concrete, wood, metal) carry
// load down to "support": anything resting on or touching natural ground (rock, soil). Load
// travels down for free, but every voxel of horizontal reach away from the nearest vertical
// support adds one voxel of span, and every voxel of hanging below what holds it two (one for
// materials that span at least 128 voxels, like metal). A voxel whose span exceeds its material's
// maxSpanVoxels cannot hold itself: the overhanging part snaps off at that point and falls.
//
// So a roof slab stays up while its walls stand, but when most walls are blown away, the part of
// the roof too far from the last wall breaks off; a wall section left hanging over a wide hole
// falls once the hole is wider than the brick can bridge.
//
// Returns the overstressed parts as clusters (connected groups of overstressed voxels), ready to
// be removed from the world and simulated as debris. Natural ground is never analysed.
[[nodiscard]] std::vector<DetachedCluster> FindOverstressedParts(const VoxelWorld& world,
                                                                 std::span<const VoxelCoord> seeds,
                                                                 const MaterialRegistry& materials,
                                                                 const StressSettings& settings,
                                                                 const ChunkKnownFunction& isChunkKnown);

} // namespace nova::voxel
