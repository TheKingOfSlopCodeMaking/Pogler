#pragma once

#include "Core/Types.h"

namespace nova::voxel {

// Edge length of one voxel, in meters (world units).
//
// NOVA uses a fixed default voxel size of 2.5 cm x 2.5 cm x 2.5 cm. Every system that converts
// between voxel coordinates and world space (meshing, physics, destruction, world generation)
// must use this constant instead of a literal. The Rust crates define the same value
// (voxel_processing::VOXEL_SIZE_METERS); the engine checks they agree at startup.
//
// Scale reference: 40 voxels per meter, 64,000 voxels per cubic meter. A 32^3 chunk spans
// 0.8 m, so chunk storage, streaming and meshing must be designed for very high voxel counts.
inline constexpr f32 kDefaultVoxelSize = 0.025f;

inline constexpr f32 kVoxelsPerMeter = 1.0f / kDefaultVoxelSize;

// Chunk edge length in voxels (compile-time configurable; must stay <= 62 so chunk-local
// vertex positions 0..edge fit the 6-bit fields of ChunkVertex).
//
// 32 is chosen so that re-meshing one chunk after a destruction event stays cheap (a 32^3
// greedy mesh is well under a millisecond in Release). At 2.5 cm voxels a chunk is 0.8 m.
// Phase 3 groups chunks into larger regions for streaming and drawing.
inline constexpr i32 kChunkEdge = 32;
inline constexpr i32 kChunkArea = kChunkEdge * kChunkEdge;
inline constexpr i32 kChunkVolume = kChunkArea * kChunkEdge;
inline constexpr f32 kChunkWorldSize = static_cast<f32>(kChunkEdge) * kDefaultVoxelSize;

static_assert(kChunkEdge > 0 && kChunkEdge <= 62, "chunk-local positions must fit in 6 bits");

// World-space position of the minimum corner of the voxel at integer coordinate v.
[[nodiscard]] constexpr f32 VoxelToWorld(i64 v) {
    return static_cast<f32>(v) * kDefaultVoxelSize;
}

} // namespace nova::voxel
