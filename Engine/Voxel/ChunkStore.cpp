#include "Voxel/ChunkStore.h"

#include <mutex>

namespace nova::voxel {

void ChunkStore::Put(ChunkCoord coord, const Chunk& chunk) {
    auto copy = std::make_unique<Chunk>(chunk);
    std::unique_lock lock(m_mutex);
    m_chunks.insert_or_assign(coord, std::move(copy));
}

std::unique_ptr<Chunk> ChunkStore::Copy(ChunkCoord coord) const {
    std::shared_lock lock(m_mutex);
    const auto it = m_chunks.find(coord);
    return it != m_chunks.end() ? std::make_unique<Chunk>(*it->second) : nullptr;
}

bool ChunkStore::Contains(ChunkCoord coord) const {
    std::shared_lock lock(m_mutex);
    return m_chunks.contains(coord);
}

size_t ChunkStore::Size() const {
    std::shared_lock lock(m_mutex);
    return m_chunks.size();
}

} // namespace nova::voxel
