#include "Voxel/Chunk.h"

#include <algorithm>
#include <bit>
#include <limits>

namespace nova::voxel {
namespace {

constexpr size_t kVolume = static_cast<size_t>(kChunkVolume);
constexpr u32 kNoEntry = std::numeric_limits<u32>::max();

size_t WordCount(u32 bits) {
    return kVolume * bits / 64;
}

// Material id -> palette index scratch table, one per thread (generation runs on workers).
// Only entries that were set are reset afterwards, so building a palette is O(voxels).
std::vector<u32>& PaletteLookup() {
    thread_local std::vector<u32> lookup(size_t{std::numeric_limits<MaterialId>::max()} + 1, kNoEntry);
    return lookup;
}

} // namespace

u32 ChunkBitsForPaletteSize(size_t paletteSize) {
    if (paletteSize <= 1) return 0;
    if (paletteSize <= 2) return 1;
    if (paletteSize <= 4) return 2;
    if (paletteSize <= 16) return 4;
    if (paletteSize <= 256) return 8;
    return 16;
}

Chunk::Chunk(Voxel fill) : m_palette{fill}, m_solidCount(fill.IsSolid() ? static_cast<u32>(kVolume) : 0u) {}

Chunk Chunk::FromMaterials(std::span<const MaterialId> materials) {
    NOVA_VERIFY(materials.size() == kVolume, "FromMaterials needs exactly kChunkVolume entries");

    std::vector<u32>& lookup = PaletteLookup();
    Chunk chunk;
    chunk.m_palette.clear();
    std::vector<u32> indices(kVolume);
    u32 solid = 0;
    for (size_t i = 0; i < kVolume; ++i) {
        const MaterialId m = materials[i];
        u32& entry = lookup[m];
        if (entry == kNoEntry) {
            entry = static_cast<u32>(chunk.m_palette.size());
            chunk.m_palette.push_back(Voxel{m});
        }
        indices[i] = entry;
        solid += m != kAirMaterial ? 1u : 0u;
    }
    for (const Voxel& v : chunk.m_palette) {
        lookup[v.material] = kNoEntry;
    }

    chunk.m_solidCount = solid;
    chunk.m_bits = ChunkBitsForPaletteSize(chunk.m_palette.size());
    if (chunk.m_bits > 0) {
        chunk.m_words.assign(WordCount(chunk.m_bits), 0);
        for (size_t i = 0; i < kVolume; ++i) {
            chunk.SetPaletteIndexAt(i, indices[i]);
        }
    }
    return chunk;
}

void Chunk::Set(i32 x, i32 y, i32 z, Voxel voxel) {
    NOVA_ASSERT(InBounds(x, y, z));
    const size_t i = Index(x, y, z);
    const Voxel old = m_palette[PaletteIndexAt(i)];
    if (old == voxel) {
        return;
    }
    m_solidCount += static_cast<u32>(voxel.IsSolid()) - static_cast<u32>(old.IsSolid());
    SetPaletteIndexAt(i, FindOrAddPaletteEntry(voxel));
}

void Chunk::SetRow(i32 y, i32 z, u32 mask, Voxel voxel) {
    if (mask == 0) {
        return;
    }
    const u32 solidBefore = SolidRow(y, z) & mask;
    const u32 entry = FindOrAddPaletteEntry(voxel);
    const size_t start = Index(0, y, z);
    if (m_bits > 0) {
        for (u32 rest = mask; rest != 0; rest &= rest - 1) {
            SetPaletteIndexAt(start + static_cast<size_t>(std::countr_zero(rest)), entry);
        }
    }
    m_solidCount += (voxel.IsSolid() ? static_cast<u32>(std::popcount(mask)) : 0u) - static_cast<u32>(std::popcount(solidBefore));
}

u32 Chunk::SolidRow(i32 y, i32 z) const {
    if (m_bits == 0) {
        return m_palette[0].IsSolid() ? ~0u : 0u;
    }
    if (m_solidCount == 0) {
        return 0;
    }
    if (m_solidCount == kVolume) {
        return ~0u;
    }
    const size_t start = Index(0, y, z);
    u32 solid = 0;
    for (u32 x = 0; x < static_cast<u32>(kChunkEdge); ++x) {
        solid |= static_cast<u32>(m_palette[PaletteIndexAt(start + x)].IsSolid()) << x;
    }
    return solid;
}

void Chunk::Fill(Voxel voxel) {
    m_palette.assign(1, voxel);
    m_words.clear();
    m_words.shrink_to_fit();
    m_bits = 0;
    m_solidCount = voxel.IsSolid() ? static_cast<u32>(kVolume) : 0u;
}

void Chunk::DecodeRow(i32 y, i32 z, Voxel* out) const {
    const size_t start = Index(0, y, z);
    if (m_bits == 0) {
        std::fill_n(out, kChunkEdge, m_palette[0]);
        return;
    }
    for (i32 x = 0; x < kChunkEdge; ++x) {
        out[x] = m_palette[PaletteIndexAt(start + static_cast<size_t>(x))];
    }
}

void Chunk::DecodeTo(std::span<Voxel> out) const {
    NOVA_VERIFY(out.size() == kVolume, "DecodeTo needs exactly kChunkVolume entries");
    for (i32 y = 0; y < kChunkEdge; ++y) {
        for (i32 z = 0; z < kChunkEdge; ++z) {
            DecodeRow(y, z, out.data() + Index(0, y, z));
        }
    }
}

void Chunk::DecodeMaterials(std::span<MaterialId> out) const {
    NOVA_VERIFY(out.size() == kVolume, "DecodeMaterials needs exactly kChunkVolume entries");
    for (size_t i = 0; i < kVolume; ++i) {
        out[i] = m_palette[PaletteIndexAt(i)].material;
    }
}

void Chunk::Compact() {
    std::vector<MaterialId> materials(kVolume);
    DecodeMaterials(materials);
    *this = FromMaterials(materials);
}

size_t Chunk::MemoryBytes() const {
    return m_palette.capacity() * sizeof(Voxel) + m_words.capacity() * sizeof(u64);
}

void Chunk::SetPaletteIndexAt(size_t i, u32 index) {
    if (m_bits == 0) {
        NOVA_ASSERT(index == 0);
        return;
    }
    const size_t bit = i * m_bits;
    const u64 mask = ((u64{1} << m_bits) - 1) << (bit & 63);
    u64& word = m_words[bit >> 6];
    word = (word & ~mask) | ((static_cast<u64>(index) << (bit & 63)) & mask);
}

u32 Chunk::FindOrAddPaletteEntry(Voxel voxel) {
    const auto it = std::find(m_palette.begin(), m_palette.end(), voxel);
    if (it != m_palette.end()) {
        return static_cast<u32>(it - m_palette.begin());
    }
    m_palette.push_back(voxel);
    const u32 needed = ChunkBitsForPaletteSize(m_palette.size());
    if (needed > m_bits) {
        Repack(needed);
    }
    return static_cast<u32>(m_palette.size() - 1);
}

void Chunk::Repack(u32 newBits) {
    if (m_bits == 0) { // all of them index 0
        m_bits = newBits;
        m_words.assign(WordCount(newBits), 0);
        return;
    }
    std::vector<u32> indices(kVolume);
    for (size_t i = 0; i < kVolume; ++i) {
        indices[i] = PaletteIndexAt(i);
    }
    m_bits = newBits;
    m_words.assign(WordCount(newBits), 0);
    for (size_t i = 0; i < kVolume; ++i) {
        SetPaletteIndexAt(i, indices[i]);
    }
}

} // namespace nova::voxel
