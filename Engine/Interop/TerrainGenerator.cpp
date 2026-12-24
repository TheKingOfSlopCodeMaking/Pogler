#include "Interop/TerrainGenerator.h"

#include <nova_ffi.h>

#include "Core/Assert.h"

namespace nova::interop {

static_assert(sizeof(voxel::MaterialId) == sizeof(uint16_t), "MaterialId crosses the ABI as uint16_t");

Result<std::unique_ptr<TerrainGenerator>> TerrainGenerator::Create(u64 seed, const Materials& materials) {
    const NovaTerrainDesc desc{
        .seed = seed,
        .materials = {.stone = materials.stone,
                      .dirt = materials.dirt,
                      .grass = materials.grass,
                      .sand = materials.sand,
                      .snow = materials.snow},
    };
    NovaTerrainGenerator* handle = nullptr;
    const NovaStatus status = nova_terrain_create(&desc, &handle);
    if (status != NOVA_STATUS_OK || !handle) {
        return MakeError("nova_terrain_create failed: {}", nova_ffi_status_string(status));
    }
    return std::unique_ptr<TerrainGenerator>(new TerrainGenerator(handle, seed));
}

TerrainGenerator::~TerrainGenerator() {
    nova_terrain_destroy(m_handle);
}

i32 TerrainGenerator::SurfaceHeight(i32 x, i32 z) const {
    i32 height = 0;
    const NovaStatus status = nova_terrain_surface_height(m_handle, x, z, &height);
    NOVA_VERIFY(status == NOVA_STATUS_OK, "nova_terrain_surface_height cannot fail with a live generator");
    return height;
}

Result<u32> TerrainGenerator::GenerateChunk(voxel::ChunkCoord coord, std::span<voxel::MaterialId> out) const {
    const NovaChunkDims dims{voxel::kChunkEdge, voxel::kChunkEdge, voxel::kChunkEdge};
    u32 solid = 0;
    const NovaStatus status =
        nova_terrain_generate_chunk(m_handle, dims, coord.x, coord.y, coord.z, out.data(), out.size(), &solid);
    if (status != NOVA_STATUS_OK) {
        return MakeError("nova_terrain_generate_chunk({}, {}, {}) failed: {}", coord.x, coord.y, coord.z,
                         nova_ffi_status_string(status));
    }
    return solid;
}

} // namespace nova::interop
