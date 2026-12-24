#pragma once

#include <functional>
#include <span>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Coordinates.h"
#include "Voxel/Voxel.h"

namespace nova::voxel {

// Returns the terrain surface height (in voxels) of global column (x, z). Must be safe to call
// from several threads at once (structures are stamped inside generation jobs).
using SurfaceHeightFunction = std::function<i32(i32 x, i32 z)>;

// Hand-placed test structures near the world origin, stamped on top of any terrain:
// a brick house with door, windows and a blasted concrete roof; a hollow stone tower;
// a wooden fence that follows the ground; three metal crates; and an open concrete water tank
// (the runtime fills it, see WaterTankInterior). All sizes are in voxels
// (2.5 cm each).
//
// Each structure is anchored to the terrain height sampled once at construction (the house
// sits on a concrete foundation and clears the terrain inside its footprint), so it works
// with any seed. Stamp() is const and thread-safe given a thread-safe height function.
class DemoStructures {
public:
    explicit DemoStructures(SurfaceHeightFunction surfaceHeight);

    // Overwrites the voxels of chunk `coord` (kChunkVolume entries, XZY) that the structures
    // occupy or carve out.
    void Stamp(ChunkCoord coord, std::span<MaterialId> materials) const;

    [[nodiscard]] bool Intersects(ChunkCoord coord) const;

    // Anchors, exposed for tests and for placing the camera.
    [[nodiscard]] i32 HouseFloorY() const { return m_houseFloor; }
    [[nodiscard]] i32 TowerBaseY() const { return m_towerBase; }
    [[nodiscard]] i32 TankBaseY() const { return m_tankBase; }

    struct Box {
        VoxelCoord min; // inclusive
        VoxelCoord max; // exclusive
        [[nodiscard]] bool Contains(i32 x, i32 y, i32 z) const {
            return x >= min.x && x < max.x && y >= min.y && y < max.y && z >= min.z && z < max.z;
        }
    };

    // The empty inside of the water tank (fill it with water to the brim).
    [[nodiscard]] Box WaterTankInterior() const;

private:
    [[nodiscard]] MaterialId HouseAt(i32 x, i32 y, i32 z, MaterialId terrain) const;
    [[nodiscard]] MaterialId TowerAt(i32 x, i32 y, i32 z) const;
    [[nodiscard]] MaterialId CrateAt(i32 x, i32 y, i32 z) const;
    [[nodiscard]] MaterialId FenceAt(i32 x, i32 y, i32 z, i32 ground) const;
    [[nodiscard]] MaterialId TankAt(i32 x, i32 y, i32 z) const;

    SurfaceHeightFunction m_surfaceHeight;
    i32 m_houseFloor = 0;
    i32 m_towerBase = 0;
    i32 m_tankBase = 0;
    std::vector<i32> m_crateBases;
    std::vector<Box> m_bounds; // world-space boxes of every structure, for Intersects()
};

} // namespace nova::voxel
