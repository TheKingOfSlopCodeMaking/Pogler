#pragma once

#include <span>
#include <vector>

#include "Core/Assert.h"
#include "Core/Types.h"
#include "Voxel/Coordinates.h"
#include "Voxel/Voxel.h"

namespace nova::voxel {

// One kChunkEdge^3 block of voxels, stored palette-compressed.
//
// Each chunk keeps a palette of the distinct voxels it contains and a bit-packed array of
// palette indices. The index width grows as needed: 0 bits (uniform chunk: just the palette
// entry), 1, 2, 4, 8 or 16 bits. Because 64 is divisible by every width, an index never
// straddles two 64-bit words.
//
// Typical sizes for a 32^3 chunk (32,768 voxels): uniform 2 bytes, 2 materials 4 KiB,
// up to 4 materials 8 KiB, up to 16 materials 16 KiB (dense would be 64 KiB).
//
// Logical layout is XZY - x fastest, then z, then y - identical to the Rust side
// (voxel_processing::ChunkDims::linear_index); a test checks the two agree.
//
// Set() never shrinks the palette (entries may become unused); Compact() rebuilds it.
class Chunk {
public:
    Chunk() : Chunk(kAir) {}
    explicit Chunk(Voxel fill);

    // Builds a chunk from kChunkVolume material ids in XZY order (the generators' output).
    static Chunk FromMaterials(std::span<const MaterialId> materials);

    [[nodiscard]] static constexpr bool InBounds(i32 x, i32 y, i32 z) {
        return x >= 0 && y >= 0 && z >= 0 && x < kChunkEdge && y < kChunkEdge && z < kChunkEdge;
    }

    [[nodiscard]] static constexpr size_t Index(i32 x, i32 y, i32 z) {
        return static_cast<size_t>(x + kChunkEdge * (z + kChunkEdge * y));
    }

    [[nodiscard]] Voxel Get(i32 x, i32 y, i32 z) const {
        NOVA_ASSERT(InBounds(x, y, z));
        return m_palette[PaletteIndexAt(Index(x, y, z))];
    }
    [[nodiscard]] Voxel Get(LocalCoord c) const { return Get(c.x, c.y, c.z); }

    void Set(i32 x, i32 y, i32 z, Voxel voxel);
    void Set(LocalCoord c, Voxel voxel) { Set(c.x, c.y, c.z, voxel); }

    void Fill(Voxel voxel);
    // Row (y, z) along X: gives the voxels of the set bits (bit n = x n) this content. Much faster than
    // Set() for many.
    void SetRow(i32 y, i32 z, u32 mask, Voxel voxel);
    // Bit n = voxel n of the row is solid.
    [[nodiscard]] u32 SolidRow(i32 y, i32 z) const;

    // Decodes the kChunkEdge voxels of row (y, z) along X into out[0 .. kChunkEdge).
    void DecodeRow(i32 y, i32 z, Voxel* out) const;
    // Decodes the whole chunk (out.size() == kChunkVolume) in XZY order.
    void DecodeTo(std::span<Voxel> out) const;
    void DecodeMaterials(std::span<MaterialId> out) const;

    // Drops unused palette entries and picks the smallest index width.
    void Compact();

    [[nodiscard]] u32 SolidCount() const { return m_solidCount; }
    [[nodiscard]] bool IsEmpty() const { return m_solidCount == 0; }
    [[nodiscard]] bool IsUniform() const { return m_bits == 0; }
    [[nodiscard]] u32 BitsPerVoxel() const { return m_bits; }
    [[nodiscard]] std::span<const Voxel> Palette() const { return m_palette; }
    // Heap bytes used by this chunk's voxel storage (palette + packed indices).
    [[nodiscard]] size_t MemoryBytes() const;

private:
    [[nodiscard]] u32 PaletteIndexAt(size_t i) const {
        if (m_bits == 0) {
            return 0;
        }
        const size_t bit = i * m_bits;
        return static_cast<u32>((m_words[bit >> 6] >> (bit & 63)) & ((u64{1} << m_bits) - 1));
    }
    void SetPaletteIndexAt(size_t i, u32 index);
    u32 FindOrAddPaletteEntry(Voxel voxel);
    void Repack(u32 newBits);

    std::vector<Voxel> m_palette; // never empty
    std::vector<u64> m_words;     // kChunkVolume * m_bits / 64 words
    u32 m_bits = 0;
    u32 m_solidCount = 0;
};

// Smallest supported index width able to address `paletteSize` entries.
[[nodiscard]] u32 ChunkBitsForPaletteSize(size_t paletteSize);

} // namespace nova::voxel
