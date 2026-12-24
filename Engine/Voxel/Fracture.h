#pragma once

#include <array>
#include <optional>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Connectivity.h"

namespace nova::voxel {

// Splits a voxel piece into fragments, as when a falling piece shatters on impact.
//
// `piece` is a dense local grid (DetachedCluster; its `min` is ignored, coordinates are local).
// `fragmentCount` seed voxels are picked among the solid voxels (deterministic for a given
// `seed`); every solid voxel joins the nearest seed, with a little per-voxel jitter so the
// break lines are jagged instead of perfectly flat. A Voronoi cell of a non-convex piece can be
// split in several parts, so each cell is further split into 6-connected components: every
// returned fragment is connected. Fragment `min` values are local offsets into the piece's grid.
//
// With an `impact` point (local grid coordinates) the seeds crowd around it: small fragments where
// the piece was hit, larger ones farther away.
//
// All solid voxels are returned exactly once, in some fragment (no voxel is lost or duplicated).
[[nodiscard]] std::vector<DetachedCluster> SplitIntoFragments(const DetachedCluster& piece, u32 fragmentCount, u64 seed,
                                                              const std::optional<std::array<f32, 3>>& impact = {});

// How hard hits must be and what they do. Heavy pieces hit with more energy per area of the crack
// that splits them, so they break at lower speeds and into more parts.
//
// Sudden velocity change (m/s) that breaks a piece; `strength` is the mean material strength (0..1).
[[nodiscard]] f32 BreakSpeed(f32 strength, f32 massKg);
// Fragments for an impact of `energy` joules: 2 for a light knock, up to `maxFragments`.
[[nodiscard]] u32 FragmentCount(f32 energy, f32 strength, u32 maxFragments);

} // namespace nova::voxel
