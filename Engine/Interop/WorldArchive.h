#pragma once

#include <filesystem>
#include <memory>
#include <span>
#include <unordered_map>
#include <utility>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Voxel/Chunk.h"
#include "Voxel/Coordinates.h"

namespace nova::voxel {
class VoxelWorld;
}

namespace nova::interop {

// C++ side of the world file format (implemented in Rust: world_format, nova_world_*).
// The format is documented in Docs/WorldFormat.md.

using ChunkMap = std::unordered_map<voxel::ChunkCoord, std::unique_ptr<voxel::Chunk>, voxel::ChunkCoordHash>;

struct LoadedWorld {
    u64 seed = 0;
    ChunkMap chunks;
};

using ChunkRef = std::pair<voxel::ChunkCoord, const voxel::Chunk*>;

// Writes the given chunks and the seed to `path` (atomic replace). Returns the chunk count.
Result<size_t> SaveWorld(const std::filesystem::path& path, u64 seed, std::span<const ChunkRef> chunks);

// Convenience: every chunk currently stored in `world`.
Result<size_t> SaveWorld(const std::filesystem::path& path, u64 seed, const voxel::VoxelWorld& world);

// Reads and validates a world file. Fails if the file's chunk size or voxel size differs from
// this build's (kChunkEdge, kDefaultVoxelSize).
Result<LoadedWorld> LoadWorld(const std::filesystem::path& path);

} // namespace nova::interop
