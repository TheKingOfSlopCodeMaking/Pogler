// The straightforward mesher the engine used before it worked on bit masks. Slow and simple: the
// real one has to produce exactly the same vertices in the same order.
#pragma once

#include <algorithm>

#include "Voxel/ChunkMesher.h"

namespace reference {
using namespace nova;
using namespace nova::voxel;

struct FaceAxes {
    i32 d;
    i32 sign;
    i32 u;
    i32 v;
};
inline constexpr std::array<FaceAxes, kFaceCount> kFaceAxes = {{
    {0, +1, 2, 1}, // +X: u = Z, v = Y
    {0, -1, 1, 2}, // -X: u = Y, v = Z
    {1, +1, 0, 2}, // +Y: u = X, v = Z
    {1, -1, 2, 0}, // -Y: u = Z, v = X
    {2, +1, 1, 0}, // +Z: u = Y, v = X
    {2, -1, 0, 1}, // -Z: u = X, v = Y
}};

inline void ExpandBounds(ChunkMeshData& mesh, const std::array<u32, 3>& p) {
    for (int axis = 0; axis < 3; ++axis) {
        mesh.boundsMin[axis] = std::min(mesh.boundsMin[axis], p[axis]);
        mesh.boundsMax[axis] = std::max(mesh.boundsMax[axis], p[axis]);
    }
}

// Mask key of a visible face cell: material in bits 0-15, the AO of its four corners (in EmitQuad
// order) in bits 16-23. Cells merge only when the whole key matches, so a merged quad's corner
// AO is exact for every cell it covers. 0 = no face.
constexpr u32 MakeFaceKey(MaterialId material, const std::array<u32, 4>& ao) {
    return static_cast<u32>(material) | (ao[0] << 16) | (ao[1] << 18) | (ao[2] << 20) | (ao[3] << 22);
}

inline void EmitQuad(ChunkMeshData& mesh, Face face, const FaceAxes& axes, i32 plane, i32 u0, i32 v0, i32 width, i32 height,
              u32 key) {
    const MaterialId material = static_cast<MaterialId>(key & 0xFFFFu);
    const std::array<u32, 4> ao = {(key >> 16) & 3u, (key >> 18) & 3u, (key >> 20) & 3u, (key >> 22) & 3u};
    const i32 u1 = u0 + width;
    const i32 v1 = v0 + height;
    const i32 corners[4][2] = {{u0, v0}, {u0, v1}, {u1, v1}, {u1, v0}};
    // The shared index pattern splits along corner 0-2. Put the split along the darker diagonal
    // (rotate the corners by one) so occlusion interpolates symmetrically.
    const u32 first = ao[0] + ao[2] > ao[1] + ao[3] ? 1u : 0u;
    for (u32 k = 0; k < 4; ++k) {
        const u32 c = (first + k) & 3u;
        std::array<u32, 3> p{};
        p[static_cast<size_t>(axes.d)] = static_cast<u32>(plane);
        p[static_cast<size_t>(axes.u)] = static_cast<u32>(corners[c][0]);
        p[static_cast<size_t>(axes.v)] = static_cast<u32>(corners[c][1]);
        mesh.vertices.push_back(PackChunkVertex(p[0], p[1], p[2], face, material, ao[c]));
        ExpandBounds(mesh, p);
    }
}

inline void MeshChunk(const ChunkNeighborhood& neighborhood, MeshingAlgorithm algorithm, ChunkMeshData& out) {
    out.Clear();
    if (neighborhood.CenterIsEmpty()) {
        return;
    }
    out.boundsMin = {static_cast<u32>(kChunkEdge), static_cast<u32>(kChunkEdge), static_cast<u32>(kChunkEdge)};

    const bool greedy = algorithm == MeshingAlgorithm::Greedy;
    const Voxel* voxels = neighborhood.Data();
    // Padded-array strides per axis (X, Y, Z).
    constexpr i32 kP = ChunkNeighborhood::kPaddedEdge;
    constexpr std::array<i32, 3> kStride = {1, kP * kP, kP};

    // mask[u + v * edge] = face key (MakeFaceKey) of a visible face at (u, v), or 0.
    std::array<u32, static_cast<size_t>(kChunkArea)> mask{};

    for (u32 faceIndex = 0; faceIndex < kFaceCount; ++faceIndex) {
        const Face face = static_cast<Face>(faceIndex);
        const FaceAxes& axes = kFaceAxes[faceIndex];
        const i32 neighborOffset = axes.sign * kStride[static_cast<size_t>(axes.d)];
        const i32 strideU = kStride[static_cast<size_t>(axes.u)];
        const i32 strideV = kStride[static_cast<size_t>(axes.v)];
        // Corner directions in EmitQuad order: (u0,v0) (u0,v1) (u1,v1) (u1,v0).
        constexpr i32 kCornerU[4] = {-1, -1, 1, 1};
        constexpr i32 kCornerV[4] = {-1, 1, 1, -1};

        for (i32 slice = 0; slice < kChunkEdge; ++slice) {
            // 1. Build the visibility mask for this slice.
            bool anyFace = false;
            for (i32 v = 0; v < kChunkEdge; ++v) {
                for (i32 u = 0; u < kChunkEdge; ++u) {
                    std::array<i32, 3> p{};
                    p[static_cast<size_t>(axes.d)] = slice;
                    p[static_cast<size_t>(axes.u)] = u;
                    p[static_cast<size_t>(axes.v)] = v;
                    const size_t index = ChunkNeighborhood::PaddedIndex(p[0], p[1], p[2]);
                    const Voxel voxel = voxels[index];
                    u32 key = 0;
                    const std::ptrdiff_t front = static_cast<std::ptrdiff_t>(index) + neighborOffset;
                    if (voxel.IsSolid() && !voxels[static_cast<size_t>(front)].IsSolid()) {
                        // Ambient occlusion per corner, from the three voxels around that corner in
                        // the layer in front of the face (classic voxel AO).
                        std::array<u32, 4> ao{};
                        for (int c = 0; c < 4; ++c) {
                            const std::ptrdiff_t du = kCornerU[c] * strideU;
                            const std::ptrdiff_t dv = kCornerV[c] * strideV;
                            const bool side1 = voxels[static_cast<size_t>(front + du)].IsSolid();
                            const bool side2 = voxels[static_cast<size_t>(front + dv)].IsSolid();
                            const bool corner = voxels[static_cast<size_t>(front + du + dv)].IsSolid();
                            ao[static_cast<size_t>(c)] =
                                side1 && side2 ? 0u : 3u - (static_cast<u32>(side1) + side2 + corner);
                        }
                        key = MakeFaceKey(voxel.material, ao);
                        anyFace = true;
                    }
                    mask[static_cast<size_t>(u + v * kChunkEdge)] = key;
                }
            }
            if (!anyFace) {
                continue;
            }

            // 2. Cover the mask with quads.
            const i32 plane = axes.sign > 0 ? slice + 1 : slice;
            for (i32 v = 0; v < kChunkEdge; ++v) {
                for (i32 u = 0; u < kChunkEdge;) {
                    const u32 material = mask[static_cast<size_t>(u + v * kChunkEdge)];
                    if (material == 0) {
                        ++u;
                        continue;
                    }

                    i32 width = 1;
                    i32 height = 1;
                    if (greedy) {
                        while (u + width < kChunkEdge && mask[static_cast<size_t>(u + width + v * kChunkEdge)] == material) {
                            ++width;
                        }
                        for (bool grow = true; grow && v + height < kChunkEdge;) {
                            for (i32 k = 0; k < width; ++k) {
                                if (mask[static_cast<size_t>(u + k + (v + height) * kChunkEdge)] != material) {
                                    grow = false;
                                    break;
                                }
                            }
                            if (grow) {
                                ++height;
                            }
                        }
                    }

                    EmitQuad(out, face, axes, plane, u, v, width, height, material);

                    for (i32 dv = 0; dv < height; ++dv) {
                        std::fill_n(mask.begin() + (u + (v + dv) * kChunkEdge), width, 0u);
                    }
                    u += width;
                }
            }
        }
    }

    if (out.vertices.empty()) {
        out.Clear();
    }
}

} // namespace reference
