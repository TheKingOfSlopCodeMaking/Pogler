#pragma once

#include <array>
#include <memory>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Chunk.h"
#include "Voxel/Coordinates.h"
#include "Voxel/Voxel.h"

namespace nova::voxel {

class VoxelWorld;

// GPU vertex for chunk meshes: 8 bytes.
//   position:   bits 0-5 x, 6-11 y, 12-17 z (chunk-local corner, 0..kChunkEdge),
//               bits 18-20 face (Face enum)
//   attributes: bits 0-15 material id, bits 16-17 ambient occlusion of this corner (0 = darkest:
//               both side neighbours in front of the face are solid; 3 = open), 18-31 reserved
// Each quad is 4 consecutive vertices; all quads share one index pattern (QuadIndexPattern).
struct ChunkVertex {
    u32 position = 0;
    u32 attributes = 0;
};
static_assert(sizeof(ChunkVertex) == 8);

[[nodiscard]] constexpr ChunkVertex PackChunkVertex(u32 x, u32 y, u32 z, Face face, MaterialId material, u32 ao = 3) {
    return {x | (y << 6) | (z << 12) | (static_cast<u32>(face) << 18), static_cast<u32>(material) | ((ao & 3u) << 16)};
}

struct UnpackedChunkVertex {
    u32 x, y, z;
    Face face;
    MaterialId material;
    u32 ao;
};

[[nodiscard]] constexpr UnpackedChunkVertex UnpackChunkVertex(ChunkVertex v) {
    return {v.position & 63u, (v.position >> 6) & 63u, (v.position >> 12) & 63u,
            static_cast<Face>((v.position >> 18) & 7u), static_cast<MaterialId>(v.attributes & 0xFFFFu),
            (v.attributes >> 16) & 3u};
}

// Index pattern for quad q: 4q + {0, 1, 2, 0, 2, 3}. Corners are emitted clockwise as seen
// from outside the voxel, which Direct3D treats as front-facing by default.
inline constexpr std::array<u32, 6> kQuadIndexPattern = {0, 1, 2, 0, 2, 3};
inline constexpr u32 kVerticesPerQuad = 4;
inline constexpr u32 kIndicesPerQuad = 6;
// Worst case: a 3D checkerboard exposes all 6 faces of half the voxels.
inline constexpr u32 kMaxQuadsPerChunk = static_cast<u32>(kChunkVolume) / 2 * kFaceCount;

struct ChunkMeshData {
    std::vector<ChunkVertex> vertices;
    // Chunk-local bounds of the mesh, in voxels (valid when not empty).
    std::array<u32, 3> boundsMin{0, 0, 0};
    std::array<u32, 3> boundsMax{0, 0, 0};

    [[nodiscard]] bool IsEmpty() const { return vertices.empty(); }
    [[nodiscard]] u32 QuadCount() const { return static_cast<u32>(vertices.size() / kVerticesPerQuad); }
    void Clear() {
        vertices.clear();
        boundsMin = {0, 0, 0};
        boundsMax = {0, 0, 0};
    }
};

// A chunk plus a one-voxel shell copied from its 26 neighbours, so the mesher can decide face
// visibility at chunk borders without touching the world. Indices run from -1 to kChunkEdge.
class ChunkNeighborhood {
public:
    static constexpr i32 kPaddedEdge = kChunkEdge + 2;

    ChunkNeighborhood();

    void Gather(const VoxelWorld& world, ChunkCoord coord);
    // The same in two steps, so that the copying can be done on another thread while the world changes.
    using Chunks = std::array<std::shared_ptr<const Chunk>, 27>; // null = air
    [[nodiscard]] static Chunks Share(const VoxelWorld& world, ChunkCoord coord);
    void Gather(const Chunks& chunks);

    [[nodiscard]] Voxel At(i32 x, i32 y, i32 z) const { return m_voxels[PaddedIndex(x, y, z)]; }
    [[nodiscard]] bool CenterIsEmpty() const { return m_centerEmpty; }
    [[nodiscard]] const Voxel* Data() const { return m_voxels.data(); }

    // x, y, z in [-1, kChunkEdge]; same XZY order as Chunk.
    [[nodiscard]] static constexpr size_t PaddedIndex(i32 x, i32 y, i32 z) {
        return static_cast<size_t>((x + 1) + kPaddedEdge * ((z + 1) + kPaddedEdge * (y + 1)));
    }

private:
    std::vector<Voxel> m_voxels;
    bool m_centerEmpty = true;
};

enum class MeshingAlgorithm {
    Naive,  // one quad per visible voxel face (reference implementation)
    Greedy, // merges coplanar, same-material faces into maximal rectangles
};

// Builds the mesh for the center chunk of `neighborhood` into `out` (cleared first).
// A face is emitted when a solid voxel borders air; faces between two solid voxels are hidden
// regardless of material (no transparent materials yet).
void MeshChunk(const ChunkNeighborhood& neighborhood, MeshingAlgorithm algorithm, ChunkMeshData& out);

// The same for chunks far away, out of cubes of 2^level voxels: a cube is there if any voxel in it is, with
// the material of the uppermost. So a coarse mesh covers the exact one everywhere, and next to chunks of
// another level it shows its sides wherever the neighbour's voxels leave them open: no gaps between levels.
inline constexpr u32 kMaxMeshLevel = 3;
void MeshChunkCoarse(const ChunkNeighborhood& neighborhood, u32 level, ChunkMeshData& out);

} // namespace nova::voxel
