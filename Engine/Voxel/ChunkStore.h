#pragma once

#include <memory>
#include <shared_mutex>
#include <unordered_map>

#include "Voxel/Chunk.h"
#include "Voxel/Coordinates.h"

namespace nova::voxel {

// Chunks whose content must not be regenerated: loaded from the world file, or edited by the
// player and then streamed out. The chunk generator consults the store first, so edits survive
// leaving and returning. An all-air entry means "this chunk is empty now" (e.g. blown away).
//
// Thread-safe: generation jobs read concurrently (shared lock); the main thread writes.
class ChunkStore {
public:
    void Put(ChunkCoord coord, const Chunk& chunk);
    void PutAir(ChunkCoord coord) { Put(coord, Chunk{}); }

    // Returns a copy of the stored chunk, or nullptr if the coordinate is not in the store.
    [[nodiscard]] std::unique_ptr<Chunk> Copy(ChunkCoord coord) const;
    [[nodiscard]] bool Contains(ChunkCoord coord) const;
    [[nodiscard]] size_t Size() const;

    // Calls fn(coord, const Chunk&) for every entry while holding a shared lock.
    template <class Fn>
    void ForEach(Fn&& fn) const {
        std::shared_lock lock(m_mutex);
        for (const auto& [coord, chunk] : m_chunks) {
            fn(coord, *chunk);
        }
    }

private:
    mutable std::shared_mutex m_mutex;
    std::unordered_map<ChunkCoord, std::unique_ptr<Chunk>, ChunkCoordHash> m_chunks;
};

} // namespace nova::voxel
