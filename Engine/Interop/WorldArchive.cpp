#include "Interop/WorldArchive.h"

#include <cmath>
#include <string>
#include <vector>

#include <nova_ffi.h>

#include "Voxel/VoxelConstants.h"
#include "Voxel/VoxelWorld.h"

namespace nova::interop {
namespace {

constexpr u32 VoxelSizeMicrometres() {
    return static_cast<u32>(voxel::kDefaultVoxelSize * 1'000'000.0f + 0.5f);
}

std::string ToUtf8(const std::filesystem::path& path) {
    const std::u8string u8 = path.u8string();
    return {u8.begin(), u8.end()};
}

// Owns a Rust handle and releases it with the matching destroy function.
template <class T, void (*Destroy)(T*)>
struct RustHandle {
    T* ptr = nullptr;
    RustHandle() = default;
    RustHandle(const RustHandle&) = delete;
    RustHandle& operator=(const RustHandle&) = delete;
    ~RustHandle() { Destroy(ptr); }
};

} // namespace

Result<size_t> SaveWorld(const std::filesystem::path& path, u64 seed, std::span<const ChunkRef> chunks) {
    const NovaWorldHeader header{voxel::kChunkEdge, VoxelSizeMicrometres(), seed};
    RustHandle<NovaWorldWriter, nova_world_writer_destroy> writer;
    if (const NovaStatus s = nova_world_writer_create(&header, &writer.ptr); s != NOVA_STATUS_OK) {
        return MakeError("nova_world_writer_create failed: {}", nova_ffi_status_string(s));
    }

    std::vector<voxel::MaterialId> buffer(static_cast<size_t>(voxel::kChunkVolume));
    for (const auto& [coord, chunk] : chunks) {
        chunk->DecodeMaterials(buffer);
        const NovaStatus s =
            nova_world_writer_add_chunk(writer.ptr, coord.x, coord.y, coord.z, buffer.data(), buffer.size());
        if (s != NOVA_STATUS_OK) {
            return MakeError("nova_world_writer_add_chunk failed: {}", nova_ffi_status_string(s));
        }
    }

    const std::string utf8 = ToUtf8(path);
    if (const NovaStatus s = nova_world_writer_write(writer.ptr, utf8.c_str()); s != NOVA_STATUS_OK) {
        return MakeError("Saving world to '{}' failed: {}", utf8, nova_ffi_status_string(s));
    }
    return chunks.size();
}

Result<size_t> SaveWorld(const std::filesystem::path& path, u64 seed, const voxel::VoxelWorld& world) {
    std::vector<ChunkRef> chunks;
    chunks.reserve(world.ChunkCount());
    world.ForEachChunk([&](voxel::ChunkCoord coord, const voxel::Chunk& chunk) { chunks.emplace_back(coord, &chunk); });
    return SaveWorld(path, seed, chunks);
}

Result<LoadedWorld> LoadWorld(const std::filesystem::path& path) {
    const std::string utf8 = ToUtf8(path);
    RustHandle<NovaWorldReader, nova_world_reader_destroy> reader;
    if (const NovaStatus s = nova_world_reader_open(utf8.c_str(), &reader.ptr); s != NOVA_STATUS_OK) {
        return MakeError("Loading world '{}' failed: {}", utf8, nova_ffi_status_string(s));
    }

    NovaWorldHeader header{};
    if (const NovaStatus s = nova_world_reader_header(reader.ptr, &header); s != NOVA_STATUS_OK) {
        return MakeError("nova_world_reader_header failed: {}", nova_ffi_status_string(s));
    }
    if (header.chunk_edge != static_cast<u32>(voxel::kChunkEdge)) {
        return MakeError("World '{}' uses {}^3 chunks; this build uses {}^3", utf8, header.chunk_edge, voxel::kChunkEdge);
    }
    if (header.voxel_size_um != VoxelSizeMicrometres()) {
        return MakeError("World '{}' uses {} um voxels; this build uses {} um", utf8, header.voxel_size_um,
                         VoxelSizeMicrometres());
    }

    LoadedWorld loaded;
    loaded.seed = header.seed;
    const size_t count = nova_world_reader_chunk_count(reader.ptr);
    loaded.chunks.reserve(count);
    std::vector<voxel::MaterialId> buffer(static_cast<size_t>(voxel::kChunkVolume));
    for (size_t i = 0; i < count; ++i) {
        voxel::ChunkCoord coord;
        const NovaStatus s =
            nova_world_reader_chunk(reader.ptr, i, &coord.x, &coord.y, &coord.z, buffer.data(), buffer.size());
        if (s != NOVA_STATUS_OK) {
            return MakeError("nova_world_reader_chunk({}) failed: {}", i, nova_ffi_status_string(s));
        }
        loaded.chunks.insert_or_assign(coord, std::make_unique<voxel::Chunk>(voxel::Chunk::FromMaterials(buffer)));
    }
    return loaded;
}

} // namespace nova::interop
