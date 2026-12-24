#pragma once

#include <deque>
#include <memory>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Net/Packet.h"
#include "Voxel/Materials.h"
#include "Voxel/VoxelWorld.h"

namespace nova {

// Two games on two computers do the same things to the same world, but never quite: debris falls
// differently, blasts come in another order. So they compare the chunks that were changed once those have
// been left alone for a moment, and one of them (the host) sends what differs.
//
// Material ids depend on the order in which models were loaded, so contents are compared and sent by the
// names of the materials.
[[nodiscard]] u64 ContentHash(const voxel::Chunk* chunk, const voxel::MaterialRegistry& materials); // null = air

void WriteChunk(net::PacketWriter& out, const voxel::Chunk* chunk, const voxel::MaterialRegistry& materials);
// An error if it is nonsense, or has materials that are not known here (yet).
[[nodiscard]] Result<std::shared_ptr<voxel::Chunk>> ReadChunk(net::PacketReader& in, const voxel::MaterialRegistry& materials);

// Keeps the hashes of all chunks that were changed. Main thread only.
class ChunkHashes {
public:
    static constexpr f64 kSettledSeconds = 1.5;

    ChunkHashes(const voxel::VoxelWorld& world, const voxel::MaterialRegistry& materials) : m_world(world), m_materials(materials) {}

    using Hash = std::pair<voxel::ChunkCoord, u64>;
    // Also this one, though it was not changed here.
    void Watch(voxel::ChunkCoord coord);
    // Looks through a part of them, and hashes some of those that came to rest.
    void Update(f64 deltaSeconds);
    // Those that came to rest since the last call.
    [[nodiscard]] std::vector<Hash> TakeSettled() { return std::exchange(m_settled, {}); }
    // The hash if the chunk is at rest.
    [[nodiscard]] std::optional<u64> Find(voxel::ChunkCoord coord) const;
    [[nodiscard]] std::vector<Hash> All() const;

private:
    struct Entry {
        u64 version = 0;
        f64 since = 0.0;
        u64 hash = 0;
        bool known = false;
    };
    const voxel::VoxelWorld& m_world;
    const voxel::MaterialRegistry& m_materials;
    std::unordered_map<voxel::ChunkCoord, Entry, voxel::ChunkCoordHash> m_entries;
    std::vector<voxel::ChunkCoord> m_round; // being looked through
    size_t m_next = 0;
    std::vector<Hash> m_settled;
    f64 m_seconds = 0.0;
};

} // namespace nova
