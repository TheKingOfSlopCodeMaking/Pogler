#include "Runtime/ChunkSync.h"

#include <algorithm>
#include <array>
#include <limits>

namespace nova {
namespace {

constexpr size_t kLookedAtPerFrame = 1500;
constexpr size_t kHashedPerFrame = 24; // about 50 microseconds each
constexpr size_t kMaxPalette = 4096;
constexpr size_t kMaxName = 200;

u64 HashOf(std::string_view name) {
    u64 h = 0xCBF29CE484222325ull;
    for (const char c : name) {
        h = (h ^ static_cast<u8>(c)) * 0x100000001B3ull;
    }
    return h;
}

const std::string& NameOf(voxel::MaterialId id, const voxel::MaterialRegistry& materials) {
    static const std::string kUnknown = "?";
    const voxel::MaterialDesc* desc = materials.Find(id);
    return desc ? desc->name : kUnknown;
}

} // namespace

u64 ContentHash(const voxel::Chunk* chunk, const voxel::MaterialRegistry& materials) {
    // Of a chunk that is one material throughout: its name. Else of every voxel in order.
    if (!chunk || chunk->IsEmpty()) {
        return 1;
    }
    thread_local std::vector<voxel::MaterialId> voxels;
    voxels.resize(static_cast<size_t>(voxel::kChunkVolume));
    chunk->DecodeMaterials(voxels);
    if (std::ranges::all_of(voxels, [&](voxel::MaterialId m) { return m == voxels[0]; })) {
        return HashOf(NameOf(voxels[0], materials));
    }
    thread_local std::vector<u64> names; // by id; 0 = not looked up yet
    names.assign(materials.Count() + 1, 0);
    u64 h = 0x9E3779B97F4A7C15ull;
    for (const voxel::MaterialId m : voxels) {
        u64& name = names[std::min<size_t>(m, names.size() - 1)];
        if (name == 0) {
            name = HashOf(NameOf(m, materials)) | 1;
        }
        h = (h ^ name) * 0x2545F4914F6CDD1Dull;
        h ^= h >> 29;
    }
    return h;
}

void WriteChunk(net::PacketWriter& out, const voxel::Chunk* chunk, const voxel::MaterialRegistry& materials) {
    std::vector<voxel::MaterialId> voxels(static_cast<size_t>(voxel::kChunkVolume), voxel::kAirMaterial);
    if (chunk) {
        chunk->DecodeMaterials(voxels);
    }
    std::vector<voxel::MaterialId> palette;
    std::unordered_map<voxel::MaterialId, u16> places;
    struct Run {
        u16 length, place;
    };
    std::vector<Run> runs;
    voxel::MaterialId last = 0;
    for (const voxel::MaterialId m : voxels) {
        if (!runs.empty() && m == last && runs.back().length < std::numeric_limits<u16>::max()) {
            ++runs.back().length;
            continue;
        }
        const auto [at, added] = places.try_emplace(m, static_cast<u16>(palette.size()));
        if (added) {
            palette.push_back(m);
        }
        runs.push_back({1, at->second});
        last = m;
    }
    out.Put(static_cast<u16>(palette.size()));
    for (const voxel::MaterialId m : palette) {
        out.PutText(m == voxel::kAirMaterial ? std::string_view{} : std::string_view(NameOf(m, materials)));
    }
    out.Put(static_cast<u16>(runs.size() - 1)); // up to 32768
    for (const Run& r : runs) {
        out.Put(r.length);
        out.Put(r.place);
    }
}

Result<std::shared_ptr<voxel::Chunk>> ReadChunk(net::PacketReader& in, const voxel::MaterialRegistry& materials) {
    const size_t colors = in.Get<u16>();
    if (!in.Ok() || colors == 0 || colors > kMaxPalette) {
        return MakeError("a chunk with {} materials", colors);
    }
    std::vector<voxel::MaterialId> palette;
    for (size_t i = 0; i < colors; ++i) {
        const std::string name = in.GetText(kMaxName);
        if (!in.Ok()) {
            return MakeError("a chunk that ends early");
        }
        const auto id = name.empty() ? std::optional(voxel::kAirMaterial) : materials.FindByName(name);
        if (!id) {
            return MakeError("the material '{}' is not known here", name);
        }
        palette.push_back(*id);
    }
    const size_t runs = size_t{in.Get<u16>()} + 1;
    std::vector<voxel::MaterialId> voxels;
    voxels.reserve(static_cast<size_t>(voxel::kChunkVolume));
    for (size_t i = 0; i < runs && in.Ok(); ++i) {
        const size_t length = in.Get<u16>();
        const size_t place = in.Get<u16>();
        if (!in.Ok() || length == 0 || place >= palette.size() || voxels.size() + length > static_cast<size_t>(voxel::kChunkVolume)) {
            return MakeError("a broken chunk");
        }
        voxels.insert(voxels.end(), length, palette[place]);
    }
    if (voxels.size() != static_cast<size_t>(voxel::kChunkVolume)) {
        return MakeError("a chunk that ends early");
    }
    auto chunk = std::make_shared<voxel::Chunk>(voxel::Chunk::FromMaterials(voxels));
    return chunk->IsEmpty() ? nullptr : chunk;
}

void ChunkHashes::Watch(voxel::ChunkCoord coord) {
    if (m_entries.try_emplace(coord, Entry{m_world.Version(coord), m_seconds}).second) {
        m_round.push_back(coord);
    }
}

void ChunkHashes::Update(f64 deltaSeconds) {
    m_seconds += deltaSeconds;
    if (m_next >= m_round.size()) {
        m_next = 0;
        m_round.assign(m_world.ModifiedChunks().begin(), m_world.ModifiedChunks().end());
        for (const auto& [coord, entry] : m_entries) {
            if (!m_world.IsModified(coord)) {
                m_round.push_back(coord);
            }
        }
    }
    size_t hashed = 0;
    for (size_t i = 0; i < kLookedAtPerFrame && m_next < m_round.size() && hashed < kHashedPerFrame; ++i, ++m_next) {
        const voxel::ChunkCoord coord = m_round[m_next];
        const u64 version = m_world.Version(coord);
        const auto [at, added] = m_entries.try_emplace(coord, Entry{version, m_seconds});
        Entry& e = at->second;
        if (e.version != version) {
            e = {version, m_seconds};
        } else if (!e.known && m_seconds - e.since >= kSettledSeconds) {
            e.hash = ContentHash(m_world.FindChunk(coord), m_materials);
            e.known = true;
            m_settled.emplace_back(coord, e.hash);
            ++hashed;
        }
    }
}

std::optional<u64> ChunkHashes::Find(voxel::ChunkCoord coord) const {
    const auto at = m_entries.find(coord);
    if (at == m_entries.end() || !at->second.known || at->second.version != m_world.Version(coord)) {
        return std::nullopt;
    }
    return at->second.hash;
}

std::vector<ChunkHashes::Hash> ChunkHashes::All() const {
    std::vector<Hash> all;
    for (const auto& [coord, entry] : m_entries) {
        if (entry.known && entry.version == m_world.Version(coord)) {
            all.emplace_back(coord, entry.hash);
        }
    }
    return all;
}

} // namespace nova
