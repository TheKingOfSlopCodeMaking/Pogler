#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Connectivity.h"
#include "Voxel/Materials.h"
#include "Voxel/VoxelRaycast.h"

namespace nova::voxel {
class VoxelWorld;
}

namespace nova::destruction {

enum class DestructionKind : u8 {
    Explosion, // spherical, power falls off with distance
    Cut,       // spherical, full power up to a sharp edge (laser / cutter)
    Impact,    // like a small explosion, where a heavy piece of debris hit the world
    Build,     // fills air with a material (inverse operation; useful for testing and building)
};

const char* ToString(DestructionKind kind);

// The damage a voxel takes `distance` voxels from the center of a sphere of `radius`; it goes when
// that is more than its material's strength (see DestructionSystem). `v` seeds the jitter.
[[nodiscard]] f32 VoxelDamage(DestructionKind kind, f32 power, f64 distance, f64 radius, voxel::VoxelCoord v);

// What a destructive operation did. Consumers: logging and statistics now; in Phase 5 the
// physics system (collision updates, debris).
struct DestructionEvent {
    u64 id = 0;
    DestructionKind kind = DestructionKind::Explosion;
    voxel::VoxelSpacePoint center{}; // voxel space
    f32 radius = 0.0f;               // voxels
    f32 power = 0.0f;
    u64 voxelsChanged = 0;  // removed (or placed, for Build)
    u64 voxelsResisted = 0; // solid voxels in range that were too strong to remove
    std::vector<std::pair<voxel::MaterialId, u64>> removedByMaterial; // sorted by material id
    f64 milliseconds = 0.0;
    std::shared_ptr<const voxel::DetachedCluster> removed; // the voxels themselves (not for Build; none if nothing went)
    // With DeferCopies(): `removed` has no materials yet; call this first, on any thread, once.
    std::function<void()> copyRemoved;
    std::optional<voxel::VoxelSpacePoint> strike;          // struck by hand in this direction, rather than blown up
    std::optional<std::array<f32, 3>> motion;              // broken out by something that carries it along (voxels per second)
};

// Applies destruction to the voxel world. Separate from rendering: it only edits voxels; the
// world's dirty tracking makes WorldSystem re-mesh exactly the affected chunks (on workers),
// and its modified tracking makes the changes persist through streaming and saving.
//
// Material model: each material has a strength in [0, 1]. A voxel at distance d from the
// center is removed when
//     power * falloff(d) + jitter(voxel) > strength
// with falloff(d) = 1 - (d / radius)^2 for explosions and 1 for cuts. The jitter is a small
// deterministic per-voxel offset (±0.08 for explosions) that roughens crater edges. So weak
// materials (sand, dirt) crater widely, strong ones (concrete, metal) only near the center.
//
// Main thread only (it edits the VoxelWorld).
class DestructionSystem {
public:

    DestructionSystem(voxel::VoxelWorld& world, const voxel::MaterialRegistry& materials);

    // Materials that came with new models can be broken from now on.
    void RefreshMaterials(const voxel::MaterialRegistry& materials);

    // Copying what was removed takes longer than removing it. Leave it to whoever needs it.
    void DeferCopies() { m_deferCopies = true; }

    DestructionEvent Explode(const voxel::VoxelSpacePoint& center, f32 radiusVoxels, f32 power);
    // The same damage, done with a tool swung in `direction`.
    DestructionEvent Strike(const voxel::VoxelSpacePoint& center, const voxel::VoxelSpacePoint& direction, f32 radiusVoxels, f32 power);
    DestructionEvent Cut(const voxel::VoxelSpacePoint& center, f32 radiusVoxels, f32 power);
    // Something heavy hit the world at `center` with `energy` joules: the crater's volume grows with
    // the energy, and only hard hits break strong materials. Too weak to do damage: no event.
    std::optional<DestructionEvent> Impact(const voxel::VoxelSpacePoint& center, f32 energy);
    // Exactly these voxels were broken out by something that ran into them, and now move with it.
    std::optional<DestructionEvent> Break(std::vector<voxel::VoxelCoord> voxels, const std::array<f32, 3>& motion);
    DestructionEvent Build(const voxel::VoxelSpacePoint& center, f32 radiusVoxels, voxel::MaterialId material);

    // Events since the last call, oldest first.
    [[nodiscard]] std::vector<DestructionEvent> TakeEvents();

    [[nodiscard]] u64 TotalVoxelsRemoved() const { return m_totalRemoved; }
    [[nodiscard]] u64 EventCount() const { return m_nextId - 1; }

private:
    DestructionEvent Remove(DestructionKind kind, const voxel::VoxelSpacePoint& center, f32 radius, f32 power,
                            const std::optional<voxel::VoxelSpacePoint>& strike = {});
    [[nodiscard]] f32 StrengthOf(voxel::MaterialId id) const;

    voxel::VoxelWorld& m_world;
    bool m_deferCopies = false;
    std::vector<f32> m_strength; // indexed by MaterialId
    std::vector<DestructionEvent> m_events;
    u64 m_nextId = 1;
    u64 m_totalRemoved = 0;
};

} // namespace nova::destruction
