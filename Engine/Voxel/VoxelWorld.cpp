#include "Voxel/VoxelWorld.h"

#include <atomic>
#include <bit>
#include <tuple>

namespace nova::voxel {

Chunk* VoxelWorld::FindEditable(ChunkCoord coord) {
    const auto it = m_chunks.find(coord);
    if (it == m_chunks.end()) {
        return nullptr;
    }
    if (it->second.use_count() > 1) {
        it->second = std::make_shared<Chunk>(*it->second);
    } else {
        // Only this thread hands out references, so there is none left. What the last holder read on
        // another thread comes before what is written here.
        std::atomic_thread_fence(std::memory_order_acquire);
    }
    return it->second.get();
}

std::shared_ptr<const Chunk> VoxelWorld::ShareChunk(ChunkCoord coord) const {
    const auto it = m_chunks.find(coord);
    return it != m_chunks.end() ? it->second : nullptr;
}

const Chunk* VoxelWorld::FindChunk(ChunkCoord coord) const {
    const auto it = m_chunks.find(coord);
    return it != m_chunks.end() ? it->second.get() : nullptr;
}

void VoxelWorld::InsertChunk(ChunkCoord coord, std::unique_ptr<Chunk> chunk, bool neighborsToo) {
    m_modified.erase(coord);
    if (!chunk || chunk->IsEmpty()) {
        RemoveChunk(coord);
        return;
    }
    Bump(coord);
    m_chunks.insert_or_assign(coord, std::move(chunk));
    neighborsToo ? MarkDirtyWithNeighbors(coord) : MarkDirty(coord);
}

void VoxelWorld::RemoveChunk(ChunkCoord coord) {
    m_modified.erase(coord);
    m_versions.erase(coord);
    ++m_versionCounter;
    if (m_chunks.erase(coord) > 0) {
        m_changed.insert(coord);
        MarkDirtyWithNeighbors(coord);
    }
}

void VoxelWorld::ReplaceChunk(ChunkCoord coord, std::shared_ptr<Chunk> chunk) {
    if (!chunk || chunk->IsEmpty()) {
        m_chunks.erase(coord);
    } else {
        m_chunks.insert_or_assign(coord, std::move(chunk));
    }
    m_modified.insert(coord);
    Bump(coord);
    MarkDirtyWithNeighbors(coord);
}

std::vector<ChunkCoord> VoxelWorld::TakeChangedChunks(size_t most) {
    const auto end = m_changed.size() <= most ? m_changed.end() : std::next(m_changed.begin(), static_cast<std::ptrdiff_t>(most));
    std::vector<ChunkCoord> changed(m_changed.begin(), end);
    m_changed.erase(m_changed.begin(), end);
    return changed;
}

Voxel VoxelWorld::GetVoxel(VoxelCoord coord) const {
    const Chunk* chunk = FindChunk(ChunkOf(coord));
    return chunk ? chunk->Get(LocalOf(coord)) : kAir;
}

void VoxelWorld::SetVoxel(VoxelCoord coord, Voxel voxel) {
    const ChunkCoord chunkCoord = ChunkOf(coord);
    const LocalCoord local = LocalOf(coord);

    Chunk* chunk = FindEditable(chunkCoord);
    if (!chunk) {
        if (!voxel.IsSolid()) {
            return;
        }
        auto created = std::make_unique<Chunk>();
        chunk = created.get();
        m_chunks.emplace(chunkCoord, std::move(created));
    }
    if (chunk->Get(local) == voxel) {
        return;
    }
    chunk->Set(local, voxel);

    m_modified.insert(chunkCoord);
    Bump(chunkCoord);
    MarkDirty(chunkCoord);
    // A voxel on a chunk boundary changes the visibility of faces in the adjacent chunk.
    if (local.x == 0) MarkDirty(chunkCoord + ChunkCoord{-1, 0, 0});
    if (local.x == kChunkEdge - 1) MarkDirty(chunkCoord + ChunkCoord{1, 0, 0});
    if (local.y == 0) MarkDirty(chunkCoord + ChunkCoord{0, -1, 0});
    if (local.y == kChunkEdge - 1) MarkDirty(chunkCoord + ChunkCoord{0, 1, 0});
    if (local.z == 0) MarkDirty(chunkCoord + ChunkCoord{0, 0, -1});
    if (local.z == kChunkEdge - 1) MarkDirty(chunkCoord + ChunkCoord{0, 0, 1});

    if (chunk->IsEmpty()) {
        m_chunks.erase(chunkCoord);
    }
}

std::vector<ChunkCoord> VoxelWorld::TakeDirtyChunks() {
    std::vector<ChunkCoord> dirty(m_dirty.begin(), m_dirty.end());
    m_dirty.clear();
    return dirty;
}

u64 VoxelWorld::SolidVoxelCount() const {
    u64 total = 0;
    for (const auto& [coord, chunk] : m_chunks) {
        total += chunk->SolidCount();
    }
    return total;
}

u64 VoxelWorld::MemoryBytes() const {
    u64 total = 0;
    for (const auto& [coord, chunk] : m_chunks) {
        total += chunk->MemoryBytes() + sizeof(Chunk);
    }
    return total;
}

u64 VoxelWorld::FillBoxes(std::span<const MaterialBox> boxes, std::vector<std::pair<ChunkCoord, u64>>& touched) {
    std::vector<std::pair<ChunkCoord, u32>> parts; // chunk, box
    parts.reserve(boxes.size() + boxes.size() / 2);
    for (u32 i = 0; i < boxes.size(); ++i) {
        const MaterialBox& b = boxes[i];
        const ChunkCoord c0 = ChunkOf(b.min);
        const ChunkCoord c1 = ChunkOf({b.min.x + b.size[0] - 1, b.min.y + b.size[1] - 1, b.min.z + b.size[2] - 1});
        for (i32 y = c0.y; y <= c1.y; ++y) {
            for (i32 z = c0.z; z <= c1.z; ++z) {
                for (i32 x = c0.x; x <= c1.x; ++x) {
                    parts.push_back({{x, y, z}, i});
                }
            }
        }
    }
    std::sort(parts.begin(), parts.end(), [](const auto& a, const auto& b) {
        return std::tie(a.first.y, a.first.z, a.first.x, a.second) < std::tie(b.first.y, b.first.z, b.first.x, b.second);
    });
    std::vector<ChunkCoord> coords;
    std::vector<size_t> starts;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (coords.empty() || coords.back() != parts[i].first) {
            coords.push_back(parts[i].first);
            starts.push_back(i);
        }
    }
    starts.push_back(parts.size());
    std::vector<u64> versions;
    versions.reserve(coords.size());
    for (const ChunkCoord& c : coords) {
        versions.push_back(Version(c));
    }
    const u64 total = EditChunks(coords, true, [&](u32 index, Chunk& chunk) {
        ChunkEdit edit;
        const VoxelCoord origin = ChunkOrigin(coords[index]);
        for (size_t i = starts[index]; i < starts[index + 1]; ++i) {
            const MaterialBox& b = boxes[parts[i].second];
            const i32 x0 = std::max(b.min.x - origin.x, 0), x1 = std::min(b.min.x + b.size[0] - origin.x, kChunkEdge);
            const i32 y0 = std::max(b.min.y - origin.y, 0), y1 = std::min(b.min.y + b.size[1] - origin.y, kChunkEdge);
            const i32 z0 = std::max(b.min.z - origin.z, 0), z1 = std::min(b.min.z + b.size[2] - origin.z, kChunkEdge);
            if (x0 >= x1) {
                continue;
            }
            const u32 row = (~0u >> (kChunkEdge - (x1 - x0))) << x0;
            for (i32 y = y0; y < y1; ++y) {
                for (i32 z = z0; z < z1; ++z) {
                    const u32 air = row & ~chunk.SolidRow(y, z);
                    chunk.SetRow(y, z, air, Voxel{b.material});
                    edit.Note(static_cast<u32>(std::popcount(air)), y, z, air);
                }
            }
        }
        return edit;
    });
    for (size_t i = 0; i < coords.size(); ++i) {
        if (Version(coords[i]) != versions[i]) {
            touched.push_back({coords[i], versions[i]});
        }
    }
    return total;
}

void VoxelWorld::ClearVoxels(std::span<const VoxelCoord> voxels,
                             const std::function<void(ChunkCoord, std::vector<MaterialId>&&, u32)>& removed) {
    std::vector<ChunkCoord> coords;
    std::vector<size_t> starts;
    for (size_t i = 0; i < voxels.size(); ++i) {
        if (const ChunkCoord c = ChunkOf(voxels[i]); coords.empty() || coords.back() != c) {
            coords.push_back(c);
            starts.push_back(i);
        }
    }
    starts.push_back(voxels.size());
    std::vector<std::vector<MaterialId>> grids(coords.size());
    std::vector<u32> counts(coords.size(), 0);
    EditChunks(coords, false, [&](u32 index, Chunk& chunk) {
        ChunkEdit edit;
        std::vector<MaterialId>& grid = grids[index];
        grid.assign(static_cast<size_t>(kChunkVolume), kAirMaterial);
        std::vector<u32> rows(static_cast<size_t>(kChunkEdge) * kChunkEdge, 0);
        for (size_t i = starts[index]; i < starts[index + 1]; ++i) {
            const LocalCoord l = LocalOf(voxels[i]);
            rows[static_cast<size_t>(l.z + kChunkEdge * l.y)] |= 1u << l.x;
        }
        for (i32 y = 0; y < kChunkEdge; ++y) {
            for (i32 z = 0; z < kChunkEdge; ++z) {
                u32 mask = rows[static_cast<size_t>(z + kChunkEdge * y)];
                if (mask == 0) {
                    continue;
                }
                mask &= chunk.SolidRow(y, z);
                for (u32 rest = mask; rest != 0; rest &= rest - 1) {
                    const i32 x = std::countr_zero(rest);
                    grid[Chunk::Index(x, y, z)] = chunk.Get(x, y, z).material;
                }
                chunk.SetRow(y, z, mask, kAir);
                edit.Note(static_cast<u32>(std::popcount(mask)), y, z, mask);
            }
        }
        counts[index] = edit.changed;
        return edit;
    });
    for (size_t i = 0; i < coords.size(); ++i) {
        if (counts[i] > 0) {
            removed(coords[i], std::move(grids[i]), counts[i]);
        }
    }
}

void VoxelWorld::RunParallel(u32 count, const std::function<void(u32)>& fn) const {
    if (m_parallel) {
        m_parallel(count, fn);
        return;
    }
    for (u32 i = 0; i < count; ++i) {
        fn(i);
    }
}

u64 VoxelWorld::EditChunks(std::span<const ChunkCoord> coords, bool create, const std::function<ChunkEdit(u32, Chunk&)>& edit) {
    struct Slot {
        std::shared_ptr<Chunk>* stored = nullptr; // in the map, whose elements stay where they are
        std::shared_ptr<Chunk> created;
        ChunkEdit result;
    };
    std::vector<Slot> slots(coords.size());
    for (size_t i = 0; i < coords.size(); ++i) {
        if (const auto it = m_chunks.find(coords[i]); it != m_chunks.end()) {
            slots[i].stored = &it->second;
        }
    }
    RunParallel(static_cast<u32>(coords.size()), [&](u32 i) {
        Slot& s = slots[i];
        if (s.stored) {
            // As in FindEditable(); no new references are handed out while this runs.
            if (s.stored->use_count() > 1) {
                *s.stored = std::make_shared<Chunk>(**s.stored);
            } else {
                std::atomic_thread_fence(std::memory_order_acquire);
            }
            s.result = edit(i, **s.stored);
        } else if (create) {
            s.created = std::make_shared<Chunk>();
            s.result = edit(i, *s.created);
        }
    });
    u64 total = 0;
    for (size_t i = 0; i < coords.size(); ++i) {
        Slot& s = slots[i];
        if (s.result.changed == 0) {
            continue;
        }
        total += s.result.changed;
        const ChunkCoord coord = coords[i];
        m_modified.insert(coord);
        Bump(coord);
        MarkDirty(coord);
        for (u32 f = 0; f < kFaceCount; ++f) {
            if (s.result.sides & (1u << f)) {
                MarkDirty(coord + kFaceNeighbors[f]);
            }
        }
        if (s.created) {
            if (!s.created->IsEmpty()) {
                m_chunks.emplace(coord, std::move(s.created));
            }
        } else if ((*s.stored)->IsEmpty()) {
            m_chunks.erase(coord); // stays modified: "this chunk is now air"
        }
    }
    return total;
}

void VoxelWorld::MarkDirtyWithNeighbors(ChunkCoord coord) {
    MarkDirty(coord);
    for (const ChunkCoord& offset : kFaceNeighbors) {
        MarkDirty(coord + offset);
    }
}

} // namespace nova::voxel
