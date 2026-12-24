#pragma once

#include <memory>
#include <span>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Voxel/Coordinates.h"
#include "Voxel/Voxel.h"

struct NovaTerrainGenerator;

namespace nova::interop {

// RAII owner of the Rust terrain generator (nova_terrain_*). Immutable after creation:
// SurfaceHeight and GenerateChunk are safe to call from any number of threads at once.
class TerrainGenerator {
public:
    struct Materials {
        voxel::MaterialId stone = voxel::kAirMaterial;
        voxel::MaterialId dirt = voxel::kAirMaterial;
        voxel::MaterialId grass = voxel::kAirMaterial;
        voxel::MaterialId sand = voxel::kAirMaterial;
        voxel::MaterialId snow = voxel::kAirMaterial;
    };

    static Result<std::unique_ptr<TerrainGenerator>> Create(u64 seed, const Materials& materials);
    ~TerrainGenerator();

    TerrainGenerator(const TerrainGenerator&) = delete;
    TerrainGenerator& operator=(const TerrainGenerator&) = delete;

    [[nodiscard]] u64 Seed() const { return m_seed; }

    // Voxels with y < height are solid in global column (x, z).
    [[nodiscard]] i32 SurfaceHeight(i32 x, i32 z) const;

    // Fills `out` (kChunkVolume entries, XZY) and returns the solid voxel count.
    Result<u32> GenerateChunk(voxel::ChunkCoord coord, std::span<voxel::MaterialId> out) const;

private:
    TerrainGenerator(NovaTerrainGenerator* handle, u64 seed) : m_handle(handle), m_seed(seed) {}

    NovaTerrainGenerator* m_handle; // owned; released with nova_terrain_destroy
    u64 m_seed;
};

} // namespace nova::interop
