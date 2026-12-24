#include "Voxel/ChunkMesher.h"

#include <algorithm>
#include <bit>

#include "Voxel/Chunk.h"
#include "Voxel/VoxelWorld.h"

namespace nova::voxel {
namespace {

// For each face: the axis it is perpendicular to (d), the direction along d, and the two
// in-plane axes (u, v), chosen so that cross(u, v) == -normal. Emitting corners
// (u0,v0) (u0,v1) (u1,v1) (u1,v0) then gives clockwise winding seen from outside.
struct FaceAxes {
    i32 d;
    i32 sign;
    i32 u;
    i32 v;
};
constexpr std::array<FaceAxes, kFaceCount> kFaceAxes = {{
    {0, +1, 2, 1}, // +X: u = Z, v = Y
    {0, -1, 1, 2}, // -X: u = Y, v = Z
    {1, +1, 0, 2}, // +Y: u = X, v = Z
    {1, -1, 2, 0}, // -Y: u = Z, v = X
    {2, +1, 1, 0}, // +Z: u = Y, v = X
    {2, -1, 0, 1}, // -Z: u = X, v = Y
}};

void ExpandBounds(ChunkMeshData& mesh, const std::array<u32, 3>& p) {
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

void EmitQuad(ChunkMeshData& mesh, Face face, const FaceAxes& axes, i32 plane, i32 u0, i32 v0, i32 width, i32 height,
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

} // namespace

ChunkNeighborhood::ChunkNeighborhood()
    : m_voxels(static_cast<size_t>(kPaddedEdge) * kPaddedEdge * kPaddedEdge, kAir) {}

void ChunkNeighborhood::Gather(const VoxelWorld& world, ChunkCoord coord) {
    Gather(Share(world, coord));
}

ChunkNeighborhood::Chunks ChunkNeighborhood::Share(const VoxelWorld& world, ChunkCoord coord) {
    Chunks chunks;
    chunks[13] = world.ShareChunk(coord);
    if (!chunks[13]) {
        return chunks; // nothing to mesh; the shell is irrelevant
    }
    for (i32 i = 0; i < 27; ++i) {
        if (i != 13) {
            chunks[static_cast<size_t>(i)] = world.ShareChunk(coord + ChunkCoord{i % 3 - 1, i / 9 - 1, i / 3 % 3 - 1});
        }
    }
    return chunks;
}

void ChunkNeighborhood::Gather(const Chunks& chunks) {
    std::fill(m_voxels.begin(), m_voxels.end(), kAir);

    const Chunk* center = chunks[13].get();
    m_centerEmpty = center == nullptr || center->IsEmpty();
    if (m_centerEmpty) {
        return; // nothing to mesh; the shell is irrelevant
    }

    // Decode the interior row by row (rows along X are contiguous in both layouts).
    for (i32 y = 0; y < kChunkEdge; ++y) {
        for (i32 z = 0; z < kChunkEdge; ++z) {
            center->DecodeRow(y, z, m_voxels.data() + PaddedIndex(0, y, z));
        }
    }

    // Copy the one-voxel shell from each of the 26 neighbours.
    for (i32 dy = -1; dy <= 1; ++dy) {
        for (i32 dz = -1; dz <= 1; ++dz) {
            for (i32 dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0 && dz == 0) {
                    continue;
                }
                const Chunk* neighbor = chunks[static_cast<size_t>((dx + 1) + 3 * (dz + 1) + 9 * (dy + 1))].get();
                if (!neighbor) {
                    continue;
                }
                // Padded range covered by this neighbour along each axis.
                auto range = [](i32 delta, i32& first, i32& last) {
                    if (delta < 0) {
                        first = last = -1;
                    } else if (delta > 0) {
                        first = last = kChunkEdge;
                    } else {
                        first = 0;
                        last = kChunkEdge - 1;
                    }
                };
                i32 x0, x1, y0, y1, z0, z1;
                range(dx, x0, x1);
                range(dy, y0, y1);
                range(dz, z0, z1);
                for (i32 y = y0; y <= y1; ++y) {
                    for (i32 z = z0; z <= z1; ++z) {
                        if (dx == 0) { // a whole row at once
                            neighbor->DecodeRow(FloorMod(y, kChunkEdge), FloorMod(z, kChunkEdge),
                                                m_voxels.data() + PaddedIndex(0, y, z));
                            continue;
                        }
                        for (i32 x = x0; x <= x1; ++x) {
                            m_voxels[PaddedIndex(x, y, z)] =
                                neighbor->Get(FloorMod(x, kChunkEdge), FloorMod(y, kChunkEdge), FloorMod(z, kChunkEdge));
                        }
                    }
                }
            }
        }
    }
}

namespace {

// Meshes the first `edge` cells along each axis of a padded array (ChunkNeighborhood::PaddedIndex). What
// hides faces is in `cover`: the same, except perhaps for the shell.
void MeshCells(const Voxel* voxels, const Voxel* cover, i32 edge, bool greedy, bool occlusion, ChunkMeshData& out) {
    out.boundsMin = {static_cast<u32>(kChunkEdge), static_cast<u32>(kChunkEdge), static_cast<u32>(kChunkEdge)};

    // Padded-array strides per axis (X, Y, Z).
    constexpr i32 kP = ChunkNeighborhood::kPaddedEdge;
    constexpr std::array<i32, 3> kStride = {1, kP * kP, kP};

    // One bit per voxel along X (bit x + 1), a word per padded row: whole rows of faces are found,
    // and rows without any skipped, with a few operations.
    std::array<u64, static_cast<size_t>(kP) * kP> solid;
    for (size_t row = 0; row < solid.size(); ++row) {
        const Voxel* v = cover + row * static_cast<size_t>(kP);
        u64 bits = 0;
        for (i32 x = 0; x < kP; ++x) {
            bits |= static_cast<u64>(v[x].IsSolid()) << x;
        }
        solid[row] = bits;
    }

    // keys[u + v * edge] = face key (MakeFaceKey); only valid where rows[v] has bit u set.
    const u32 inside = edge == kChunkEdge ? ~0u : (1u << edge) - 1u;
    std::array<u32, static_cast<size_t>(kChunkArea)> keys;
    std::array<u32, static_cast<size_t>(kChunkArea)> faces; // visible faces: [z + y * edge], bit x

    for (u32 faceIndex = 0; faceIndex < kFaceCount; ++faceIndex) {
        const Face face = static_cast<Face>(faceIndex);
        const FaceAxes& axes = kFaceAxes[faceIndex];

        // Which voxels show this face, and in which slices there are any.
        u32 slices = 0;
        for (i32 y = 0; y < edge; ++y) {
            for (i32 z = 0; z < edge; ++z) {
                const size_t row = static_cast<size_t>((z + 1) + kP * (y + 1));
                const u64 own = solid[row];
                u64 front = 0;
                switch (axes.d) {
                case 0: front = axes.sign > 0 ? own >> 1 : own << 1; break;
                case 1: front = solid[static_cast<size_t>(static_cast<i32>(row) + axes.sign * kP)]; break;
                default: front = solid[static_cast<size_t>(static_cast<i32>(row) + axes.sign)]; break;
                }
                const u32 visible = static_cast<u32>((own & ~front) >> 1) & inside;
                faces[static_cast<size_t>(z + y * kChunkEdge)] = visible;
                slices |= axes.d == 0 ? visible : visible != 0 ? 1u << (axes.d == 1 ? y : z) : 0u;
            }
        }

        const std::ptrdiff_t neighborOffset = axes.sign * kStride[static_cast<size_t>(axes.d)];
        const std::ptrdiff_t strideU = kStride[static_cast<size_t>(axes.u)];
        const std::ptrdiff_t strideV = kStride[static_cast<size_t>(axes.v)];

        for (; slices != 0; slices &= slices - 1) {
            const i32 slice = std::countr_zero(slices);

            // 1. The slice's faces as rows of bits along u.
            std::array<u32, static_cast<size_t>(kChunkEdge)> rows{};
            const auto transpose = [&](i32 at, u32 bits) {
                for (; bits != 0; bits &= bits - 1) {
                    rows[static_cast<size_t>(std::countr_zero(bits))] |= 1u << at;
                }
            };
            for (i32 k = 0; k < edge; ++k) {
                if (axes.d == 1) { // k = z
                    const u32 bits = faces[static_cast<size_t>(k + slice * kChunkEdge)];
                    axes.u == 0 ? void(rows[static_cast<size_t>(k)] = bits) : transpose(k, bits);
                } else if (axes.d == 2) { // k = y
                    const u32 bits = faces[static_cast<size_t>(slice + k * kChunkEdge)];
                    axes.u == 0 ? void(rows[static_cast<size_t>(k)] = bits) : transpose(k, bits);
                } else { // k = y
                    for (i32 z = 0; z < edge; ++z) {
                        const u32 bit = (faces[static_cast<size_t>(z + k * kChunkEdge)] >> slice) & 1u;
                        rows[static_cast<size_t>(axes.u == 2 ? k : z)] |= bit << (axes.u == 2 ? z : k);
                    }
                }
            }

            // 2. Material and ambient occlusion of every face.
            std::array<i32, 3> p{};
            p[static_cast<size_t>(axes.d)] = slice;
            const Voxel* sliceStart = voxels + ChunkNeighborhood::PaddedIndex(p[0], p[1], p[2]);
            for (i32 v = 0; v < edge; ++v) {
                for (u32 bits = rows[static_cast<size_t>(v)]; bits != 0; bits &= bits - 1) {
                    const i32 u = std::countr_zero(bits);
                    const Voxel* voxel = sliceStart + u * strideU + v * strideV;
                    // The eight voxels around the one in front of the face (classic voxel AO).
                    if (!occlusion) {
                        keys[static_cast<size_t>(u + v * kChunkEdge)] = MakeFaceKey(voxel->material, {3, 3, 3, 3});
                        continue;
                    }
                    const Voxel* front = voxel + neighborOffset;
                    const bool left = front[-strideU].IsSolid(), right = front[strideU].IsSolid();
                    const bool below = front[-strideV].IsSolid(), above = front[strideV].IsSolid();
                    const auto corner = [](bool side1, bool side2, Voxel diagonal) {
                        return side1 && side2 ? 0u : 3u - (static_cast<u32>(side1) + side2 + diagonal.IsSolid());
                    };
                    // In EmitQuad order: (u0,v0) (u0,v1) (u1,v1) (u1,v0).
                    keys[static_cast<size_t>(u + v * kChunkEdge)] =
                        MakeFaceKey(voxel->material, {corner(left, below, front[-strideU - strideV]),
                                                      corner(left, above, front[-strideU + strideV]),
                                                      corner(right, above, front[strideU + strideV]),
                                                      corner(right, below, front[strideU - strideV])});
                }
            }

            // 3. Cover the faces with quads.
            const i32 plane = axes.sign > 0 ? slice + 1 : slice;
            for (i32 v = 0; v < edge; ++v) {
                while (rows[static_cast<size_t>(v)] != 0) {
                    const i32 u = std::countr_zero(rows[static_cast<size_t>(v)]);
                    const u32 key = keys[static_cast<size_t>(u + v * kChunkEdge)];
                    i32 width = 1;
                    i32 height = 1;
                    if (greedy) {
                        const i32 run = std::countr_one(rows[static_cast<size_t>(v)] >> u); // faces in a row
                        while (width < run && keys[static_cast<size_t>(u + width + v * kChunkEdge)] == key) {
                            ++width;
                        }
                    }
                    const u32 span = (width == kChunkEdge ? ~0u : (1u << width) - 1u) << u;
                    if (greedy) {
                        for (; v + height < edge && (rows[static_cast<size_t>(v + height)] & span) == span; ++height) {
                            const u32* next = keys.data() + u + (v + height) * kChunkEdge;
                            if (!std::all_of(next, next + width, [key](u32 k) { return k == key; })) {
                                break;
                            }
                        }
                    }
                    EmitQuad(out, face, axes, plane, u, v, width, height, key);
                    for (i32 dv = 0; dv < height; ++dv) {
                        rows[static_cast<size_t>(v + dv)] &= ~span;
                    }
                }
            }
        }
    }

    if (out.vertices.empty()) {
        out.Clear();
    }
}

} // namespace

void MeshChunk(const ChunkNeighborhood& neighborhood, MeshingAlgorithm algorithm, ChunkMeshData& out) {
    out.Clear();
    if (!neighborhood.CenterIsEmpty()) {
        MeshCells(neighborhood.Data(), neighborhood.Data(), kChunkEdge, algorithm == MeshingAlgorithm::Greedy, true, out);
    }
}

void MeshChunkCoarse(const ChunkNeighborhood& neighborhood, u32 level, ChunkMeshData& out) {
    level = std::min(level, kMaxMeshLevel);
    if (level == 0) {
        MeshChunk(neighborhood, MeshingAlgorithm::Greedy, out);
        return;
    }
    out.Clear();
    if (neighborhood.CenterIsEmpty()) {
        return;
    }
    const i32 cell = 1 << level, edge = kChunkEdge >> level;
    const Voxel* voxels = neighborhood.Data();
    constexpr std::ptrdiff_t kRow = ChunkNeighborhood::kPaddedEdge, kLayer = kRow * kRow;
    constexpr size_t kCells = static_cast<size_t>(kLayer * kRow);
    thread_local std::vector<Voxel> cells, cover;
    cells.assign(kCells, kAir);

    const auto uppermost = [&](i32 cx, i32 cy, i32 cz) {
        const Voxel* corner = voxels + ChunkNeighborhood::PaddedIndex(cx * cell, cy * cell, cz * cell);
        for (std::ptrdiff_t y = cell - 1; y >= 0; --y) {
            for (std::ptrdiff_t z = 0; z < cell; ++z) {
                const Voxel* row = corner + y * kLayer + z * kRow;
                for (std::ptrdiff_t x = 0; x < cell; ++x) {
                    if (row[x].IsSolid()) {
                        return row[x];
                    }
                }
            }
        }
        return kAir;
    };
    // The shell is one voxel thick. A cell of it is there if any of its voxels is, like the others, but it
    // covers a side only if all of them are.
    const auto shell = [&](i32 cx, i32 cy, i32 cz, bool all) {
        const auto range = [&](i32 c, i32& first, i32& last) {
            first = c < 0 ? -1 : c * cell;
            last = c < 0 ? -1 : c == edge ? kChunkEdge : first + cell - 1;
        };
        i32 x0, x1, y0, y1, z0, z1;
        range(cx, x0, x1);
        range(cy, y0, y1);
        range(cz, z0, z1);
        for (i32 y = y0; y <= y1; ++y) {
            for (i32 z = z0; z <= z1; ++z) {
                for (i32 x = x0; x <= x1; ++x) {
                    if (const Voxel v = neighborhood.At(x, y, z); v.IsSolid() != all) {
                        return v;
                    }
                }
            }
        }
        return all ? neighborhood.At(x0, y0, z0) : kAir;
    };
    const auto inShell = [&](i32 x, i32 y, i32 z) { return x < 0 || y < 0 || z < 0 || x == edge || y == edge || z == edge; };
    for (i32 y = -1; y <= edge; ++y) {
        for (i32 z = -1; z <= edge; ++z) {
            for (i32 x = -1; x <= edge; ++x) {
                cells[ChunkNeighborhood::PaddedIndex(x, y, z)] = inShell(x, y, z) ? shell(x, y, z, false) : uppermost(x, y, z);
            }
        }
    }
    cover = cells;
    for (i32 y = -1; y <= edge; ++y) {
        for (i32 z = -1; z <= edge; ++z) {
            for (i32 x = -1; x <= edge; x += y < 0 || z < 0 || y == edge || z == edge || x == edge ? 1 : edge + 1) {
                cover[ChunkNeighborhood::PaddedIndex(x, y, z)] = shell(x, y, z, true);
            }
        }
    }
    // Shading each corner of a cube by what is around it keeps most quads apart, and the shader does not
    // use it from where these meshes are.
    MeshCells(cells.data(), cover.data(), edge, true, false, out);
    for (ChunkVertex& v : out.vertices) { // positions are six bits each: from cells to voxels
        v.position = (v.position & ~0x3FFFFu) | ((v.position & 0x3FFFFu) << level);
    }
    for (size_t a = 0; a < 3; ++a) {
        out.boundsMin[a] <<= level;
        out.boundsMax[a] <<= level;
    }
}


} // namespace nova::voxel
