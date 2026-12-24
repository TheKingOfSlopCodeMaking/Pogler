#pragma once

#include <algorithm>
#include <array>
#include <functional>
#include <memory>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Voxel/Chunk.h"
#include "Voxel/Coordinates.h"

namespace nova::voxel {

// A small box of one material (rubble that came to rest).
struct MaterialBox {
    VoxelCoord min;
    std::array<u8, 3> size{};
    MaterialId material = kAirMaterial;
};

// Owns all loaded chunks, keyed by chunk coordinate (a hash map: no world-sized arrays).
//
// Chunks that contain only air are not stored; reading a missing chunk yields air.
//
// Two kinds of change tracking:
// - Dirty (for meshing): every edit marks the edited chunk dirty, plus any neighbour chunk
//   whose faces can change (an edited voxel lies on the shared boundary). The mesher takes the
//   set with TakeDirtyChunks().
// - Modified (for persistence): a chunk whose content differs from what was generated or
//   loaded for it. Set by edits, kept when an edit empties the chunk, cleared when a chunk is
//   (re)inserted or removed. Saving and streaming use it to keep player changes.
//
// Not thread-safe: only the main thread touches the world (see WorldSystem).
class VoxelWorld {
public:
    [[nodiscard]] const Chunk* FindChunk(ChunkCoord coord) const;
    // The same to keep, for reading on any thread: an edit replaces a shared chunk by a copy first, so
    // what was shared never changes. Null = air.
    [[nodiscard]] std::shared_ptr<const Chunk> ShareChunk(ChunkCoord coord) const;

    // Stores a fully built chunk (replacing any existing one). Empty chunks are dropped.
    // Marks the chunk and its six face neighbours dirty; clears its modified flag.
    // `neighborsToo`: false if whoever meshes chunks waits for all their neighbours anyway.
    void InsertChunk(ChunkCoord coord, std::unique_ptr<Chunk> chunk, bool neighborsToo = true);
    // Drops a chunk (e.g. when streaming it out); dirties neighbours, clears its modified flag.
    void RemoveChunk(ChunkCoord coord);

    [[nodiscard]] Voxel GetVoxel(VoxelCoord coord) const;
    // Creates the chunk on demand when writing a solid voxel; writing air into a missing chunk
    // is a no-op. A chunk that becomes empty is released.
    void SetVoxel(VoxelCoord coord, Voxel voxel);

    // Bulk edit of the box [min, maxExclusive): calls fn(VoxelCoord, Voxel current) -> Voxel
    // for every voxel, chunk by chunk with direct chunk access (no per-voxel map lookup).
    // Missing (all-air) chunks are visited only if visitMissingChunks is true. Dirty and
    // modified flags are updated once per touched chunk. Returns the number of changed voxels.
    template <class Fn>
    u64 EditBox(VoxelCoord min, VoxelCoord maxExclusive, bool visitMissingChunks, Fn&& fn);

    // What an edit of a chunk did: how many voxels changed, and on which of its sides some of them lie
    // (bit n = Face n).
    struct ChunkEdit {
        u32 changed = 0;
        u8 sides = 0;
        void Note(u32 count, i32 y, i32 z, u32 rowMask) { // a row along X, with a bit for each changed voxel
            changed += count;
            if (rowMask != 0) {
                sides |= static_cast<u8>(((rowMask >> 31) << static_cast<u32>(Face::PosX)) | ((rowMask & 1u) << static_cast<u32>(Face::NegX)) |
                                         (y == kChunkEdge - 1 ? 1u << static_cast<u32>(Face::PosY) : 0u) |
                                         (y == 0 ? 1u << static_cast<u32>(Face::NegY) : 0u) |
                                         (z == kChunkEdge - 1 ? 1u << static_cast<u32>(Face::PosZ) : 0u) |
                                         (z == 0 ? 1u << static_cast<u32>(Face::NegZ) : 0u));
            }
        }
    };
    // Edits several chunks (each named once) at the same time, on the threads SetParallel() gives:
    // calls edit(index, chunk) for each. Missing chunks are left out, or start as air if `create`.
    // Returns the number of changed voxels.
    u64 EditChunks(std::span<const ChunkCoord> coords, bool create, const std::function<ChunkEdit(u32, Chunk&)>& edit);

    // Runs fn(0) ... fn(count - 1), in any order and on any thread, and returns when all are done. One
    // after the other unless set.
    using ParallelRunner = std::function<void(u32 count, const std::function<void(u32)>& fn)>;
    void SetParallel(ParallelRunner runner) { m_parallel = std::move(runner); }
    void RunParallel(u32 count, const std::function<void(u32)>& fn) const;

    // Fills the air in many small boxes, chunk by chunk; solid voxels stay as they are. Returns the
    // number of voxels filled and, in `touched`, each changed chunk with its version before that.
    u64 FillBoxes(std::span<const MaterialBox> boxes, std::vector<std::pair<ChunkCoord, u64>>& touched);

    // Removes voxels, sorted so that those of a chunk follow each other. For each chunk that changed,
    // `removed` gets what was taken: a chunk-sized grid.
    void ClearVoxels(std::span<const VoxelCoord> voxels, const std::function<void(ChunkCoord, std::vector<MaterialId>&&, u32 count)>& removed);

    // Puts what is left of a chunk in its place (null = air), as an edit.
    void ReplaceChunk(ChunkCoord coord, std::shared_ptr<Chunk> chunk);

    // Chunks whose content changed since the last call (inserted, edited, removed), for whoever keeps
    // something derived from all of them (SupportGraph).
    // At most `most` of them.
    [[nodiscard]] std::vector<ChunkCoord> TakeChangedChunks(size_t most = SIZE_MAX);
    // Room for that many chunks: growing by itself stops everything for a moment when there are many.
    void Reserve(size_t chunks) {
        m_chunks.reserve(chunks);
        m_versions.reserve(chunks);
    }
    [[nodiscard]] size_t ChangedChunkCount() const { return m_changed.size(); }

    // Returns the dirty chunk coordinates and clears the dirty set.
    [[nodiscard]] std::vector<ChunkCoord> TakeDirtyChunks();
    [[nodiscard]] bool IsDirty(ChunkCoord coord) const { return m_dirty.contains(coord); }

    [[nodiscard]] bool IsModified(ChunkCoord coord) const { return m_modified.contains(coord); }

    // Changes whenever the chunk's content changes (insert, remove, edit); 0 = never seen or
    // removed. Lets derived data (collision shapes) detect that it is stale.
    // Changes with every edit, inserted or removed chunk.
    [[nodiscard]] u64 Revision() const { return m_versionCounter; }
    [[nodiscard]] u64 Version(ChunkCoord coord) const {
        const auto it = m_versions.find(coord);
        return it != m_versions.end() ? it->second : 0;
    }
    [[nodiscard]] const std::unordered_set<ChunkCoord, ChunkCoordHash>& ModifiedChunks() const { return m_modified; }

    [[nodiscard]] size_t ChunkCount() const { return m_chunks.size(); }
    [[nodiscard]] u64 SolidVoxelCount() const;
    // Heap bytes of voxel storage over all chunks (palette-compressed; excludes the map itself).
    [[nodiscard]] u64 MemoryBytes() const;

    template <class Fn>
    void ForEachChunk(Fn&& fn) const {
        for (const auto& [coord, chunk] : m_chunks) {
            fn(coord, *chunk);
        }
    }

private:
    [[nodiscard]] Chunk* FindEditable(ChunkCoord coord);
    void MarkDirty(ChunkCoord coord) { m_dirty.insert(coord); }
    void Bump(ChunkCoord coord) {
        m_versions[coord] = ++m_versionCounter;
        m_changed.insert(coord);
    }
    void MarkDirtyWithNeighbors(ChunkCoord coord);

    ParallelRunner m_parallel;
    std::unordered_map<ChunkCoord, std::shared_ptr<Chunk>, ChunkCoordHash> m_chunks;
    std::unordered_set<ChunkCoord, ChunkCoordHash> m_dirty;
    std::unordered_set<ChunkCoord, ChunkCoordHash> m_modified;
    std::unordered_set<ChunkCoord, ChunkCoordHash> m_changed;
    std::unordered_map<ChunkCoord, u64, ChunkCoordHash> m_versions;
    u64 m_versionCounter = 0;
};

template <class Fn>
u64 VoxelWorld::EditBox(VoxelCoord min, VoxelCoord maxExclusive, bool visitMissingChunks, Fn&& fn) {
    if (maxExclusive.x <= min.x || maxExclusive.y <= min.y || maxExclusive.z <= min.z) {
        return 0;
    }
    const ChunkCoord c0 = ChunkOf(min);
    const ChunkCoord c1 = ChunkOf({maxExclusive.x - 1, maxExclusive.y - 1, maxExclusive.z - 1});
    u64 changedTotal = 0;

    for (i32 cy = c0.y; cy <= c1.y; ++cy) {
        for (i32 cz = c0.z; cz <= c1.z; ++cz) {
            for (i32 cx = c0.x; cx <= c1.x; ++cx) {
                const ChunkCoord coord{cx, cy, cz};
                Chunk* chunk = FindEditable(coord);
                std::unique_ptr<Chunk> created;
                if (!chunk) {
                    if (!visitMissingChunks) {
                        continue;
                    }
                    created = std::make_unique<Chunk>();
                    chunk = created.get();
                }

                const VoxelCoord origin = ChunkOrigin(coord);
                const i32 x0 = std::max(min.x - origin.x, 0), x1 = std::min(maxExclusive.x - origin.x, kChunkEdge);
                const i32 y0 = std::max(min.y - origin.y, 0), y1 = std::min(maxExclusive.y - origin.y, kChunkEdge);
                const i32 z0 = std::max(min.z - origin.z, 0), z1 = std::min(maxExclusive.z - origin.z, kChunkEdge);

                u64 changed = 0;
                bool touches[kFaceCount] = {};
                for (i32 y = y0; y < y1; ++y) {
                    for (i32 z = z0; z < z1; ++z) {
                        for (i32 x = x0; x < x1; ++x) {
                            const Voxel current = chunk->Get(x, y, z);
                            const Voxel next = fn(VoxelCoord{origin.x + x, origin.y + y, origin.z + z}, current);
                            if (next == current) {
                                continue;
                            }
                            chunk->Set(x, y, z, next);
                            ++changed;
                            touches[static_cast<size_t>(Face::PosX)] |= x == kChunkEdge - 1;
                            touches[static_cast<size_t>(Face::NegX)] |= x == 0;
                            touches[static_cast<size_t>(Face::PosY)] |= y == kChunkEdge - 1;
                            touches[static_cast<size_t>(Face::NegY)] |= y == 0;
                            touches[static_cast<size_t>(Face::PosZ)] |= z == kChunkEdge - 1;
                            touches[static_cast<size_t>(Face::NegZ)] |= z == 0;
                        }
                    }
                }
                if (changed == 0) {
                    continue;
                }
                changedTotal += changed;
                m_modified.insert(coord);
                Bump(coord);
                MarkDirty(coord);
                for (u32 f = 0; f < kFaceCount; ++f) {
                    if (touches[f]) {
                        MarkDirty(coord + kFaceNeighbors[f]);
                    }
                }
                if (created) {
                    if (!created->IsEmpty()) {
                        m_chunks.emplace(coord, std::move(created));
                    }
                } else if (chunk->IsEmpty()) {
                    m_chunks.erase(coord); // stays modified: "this chunk is now air"
                }
            }
        }
    }
    return changedTotal;
}

} // namespace nova::voxel
