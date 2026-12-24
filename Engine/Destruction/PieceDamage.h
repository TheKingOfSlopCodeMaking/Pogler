#pragma once

#include <array>
#include <optional>
#include <vector>

#include "Core/Types.h"
#include "Destruction/DestructionSystem.h"
#include "Voxel/Connectivity.h"

namespace nova::destruction {

// An explosion or a cut as a loose piece of debris sees it: in the local coordinates of its grid.
struct PieceHit {
    DestructionKind kind = DestructionKind::Explosion;
    std::array<f64, 3> center{}; // voxels
    f32 radius = 0.0f;           // voxels
    f32 power = 0.0f;
    std::optional<std::array<f32, 3>> strike{}; // done by hand, swung in this direction (world)
};

// True if the sphere reaches the grid's box at all.
[[nodiscard]] bool Reaches(const PieceHit& hit, const std::array<i32, 3>& size);

// Removes the voxels the hits destroy, by the same rule as in the world (VoxelDamage against the
// material's strength), and returns how many. Thread-safe on separate pieces. What goes is added to
// `lost`, a grid of the same size, if given.
u64 DamagePiece(voxel::DetachedCluster& piece, const std::vector<PieceHit>& hits, const voxel::MaterialRegistry& materials,
                voxel::DetachedCluster* lost = nullptr);

} // namespace nova::destruction
