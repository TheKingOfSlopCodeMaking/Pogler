#include "Voxel/LightCells.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace nova::voxel {

u32 PackSharedExponent(const LinearColor& c) {
    constexpr f32 kMax = 65408.0f; // (2^9 - 1) / 2^9 * 2^16
    const f32 r = std::clamp(c.r, 0.0f, kMax), g = std::clamp(c.g, 0.0f, kMax), b = std::clamp(c.b, 0.0f, kMax);
    const f32 largest = std::max({r, g, b});
    if (largest < 1e-6f) {
        return 0;
    }
    i32 exponent = std::max(-16, static_cast<i32>(std::floor(std::log2(largest)))) + 1; // value = m / 512 * 2^exponent
    if (std::lround(largest / std::ldexp(1.0f, exponent - 9)) == 512) {
        ++exponent;
    }
    const f32 scale = std::ldexp(1.0f, 9 - exponent);
    const auto mantissa = [&](f32 v) { return static_cast<u32>(std::lround(v * scale)); };
    return mantissa(r) | (mantissa(g) << 9) | (mantissa(b) << 18) | (static_cast<u32>(exponent + 15) << 27);
}

LinearColor UnpackSharedExponent(u32 v) {
    const f32 scale = std::ldexp(1.0f, static_cast<i32>(v >> 27) - 24);
    return {static_cast<f32>(v & 511u) * scale, static_cast<f32>((v >> 9) & 511u) * scale, static_cast<f32>((v >> 18) & 511u) * scale};
}

std::vector<GlowBlock> FindGlow(const ChunkLightCells& cells, i32 edge) {
    std::vector<GlowBlock> out;
    if (!cells.glows) {
        return out;
    }
    for (i32 by = 0; by < kLightCellsPerChunk; by += edge) {
        for (i32 bz = 0; bz < kLightCellsPerChunk; bz += edge) {
            for (i32 bx = 0; bx < kLightCellsPerChunk; bx += edge) {
                std::array<std::array<f32, 64>, 3> seen{};
                std::array<i32, 3> low{8, 8, 8}, high{-1, -1, -1};
                LinearColor sum{0, 0, 0};
                f32 weight = 0.0f;
                for (i32 y = 0; y < edge; ++y) {
                    for (i32 z = 0; z < edge; ++z) {
                        for (i32 x = 0; x < edge; ++x) {
                            const std::array<i32, 3> at{bx + x, by + y, bz + z};
                            const size_t i = static_cast<size_t>(at[0] + 8 * (at[2] + 8 * at[1]));
                            const f32 c = static_cast<f32>(cells.albedo[i] >> 24) / 255.0f;
                            if (cells.emission[i] == 0 || c == 0.0f) {
                                continue;
                            }
                            const LinearColor e = UnpackSharedExponent(cells.emission[i]);
                            sum = {sum.r + e.r * c, sum.g + e.g * c, sum.b + e.b * c};
                            weight += c;
                            const std::array<size_t, 3> column{static_cast<size_t>(y * 8 + z), static_cast<size_t>(z * 8 + x), static_cast<size_t>(y * 8 + x)};
                            for (size_t a = 0; a < 3; ++a) {
                                seen[a][column[a]] = std::max(seen[a][column[a]], c);
                                low[a] = std::min(low[a], at[a]);
                                high[a] = std::max(high[a], at[a] + 1);
                            }
                        }
                    }
                }
                if (weight == 0.0f) {
                    continue;
                }
                GlowBlock& b = out.emplace_back();
                b.emission = {sum.r / weight, sum.g / weight, sum.b / weight};
                for (size_t a = 0; a < 3; ++a) {
                    b.center[a] = static_cast<f32>(low[a] + high[a]) * 0.5f;
                    b.halfSize[a] = static_cast<f32>(high[a] - low[a]) * 0.5f;
                    for (const f32 c : seen[a]) {
                        b.area[a] += c;
                    }
                }
            }
        }
    }
    return out;
}

void CoarsenLightCells(const ChunkLightCells* cells, const std::array<i32, 3>& part, ChunkLightCells& out) {
    constexpr i32 kFine = kCoarseLightChunks;                    // fine cells per coarse cell and axis
    constexpr i32 kParts = kLightCellsPerChunk / kFine;          // coarse cells per chunk and axis
    constexpr f32 kColumn = 1.0f / static_cast<f32>(kFine * kFine);
    for (i32 cy = 0; cy < kParts; ++cy) {
        for (i32 cz = 0; cz < kParts; ++cz) {
            for (i32 cx = 0; cx < kParts; ++cx) {
                const size_t to = static_cast<size_t>(part[0] * kParts + cx + 8 * (part[2] * kParts + cz + 8 * (part[1] * kParts + cy)));
                out.albedo[to] = 0;
                out.emission[to] = 0;
                if (!cells || cells->empty) {
                    continue;
                }
                // Seen along each axis: how much is covered, and the light of the cell that shines most
                // in each column (those behind it are hidden).
                std::array<std::array<f32, 16>, 3> cover{};
                std::array<std::array<f32, 16>, 3> brightest{};
                std::array<std::array<LinearColor, 16>, 3> light{};
                LinearColor color{0, 0, 0};
                f32 weight = 0.0f;
                for (i32 y = 0; y < kFine; ++y) {
                    for (i32 z = 0; z < kFine; ++z) {
                        for (i32 x = 0; x < kFine; ++x) {
                            const size_t i = static_cast<size_t>(cx * kFine + x + 8 * (cz * kFine + z + 8 * (cy * kFine + y)));
                            const u32 albedo = cells->albedo[i];
                            const f32 c = static_cast<f32>(albedo >> 24) / 255.0f;
                            if (c == 0.0f) {
                                continue;
                            }
                            const auto linear = [&](u32 shift) {
                                const f32 root = static_cast<f32>((albedo >> shift) & 255u) / 255.0f;
                                return root * root;
                            };
                            color.r += linear(0) * c;
                            color.g += linear(8) * c;
                            color.b += linear(16) * c;
                            weight += c;
                            const LinearColor e = UnpackSharedExponent(cells->emission[i]);
                            const f32 shines = (e.r + e.g + e.b) * c;
                            const std::array<size_t, 3> column{static_cast<size_t>(y * 4 + z), static_cast<size_t>(z * 4 + x), static_cast<size_t>(y * 4 + x)};
                            for (size_t a = 0; a < 3; ++a) {
                                cover[a][column[a]] = std::max(cover[a][column[a]], c);
                                if (shines > brightest[a][column[a]]) {
                                    brightest[a][column[a]] = shines;
                                    light[a][column[a]] = {e.r * c, e.g * c, e.b * c};
                                }
                            }
                        }
                    }
                }
                if (weight == 0.0f) {
                    continue;
                }
                f32 covered = 0.0f, most = 0.0f;
                LinearColor glow{0, 0, 0};
                for (size_t a = 0; a < 3; ++a) {
                    f32 sum = 0.0f, bright = 0.0f;
                    LinearColor l{0, 0, 0};
                    for (size_t i = 0; i < 16; ++i) {
                        sum += cover[a][i] * kColumn;
                        bright += brightest[a][i];
                        l = {l.r + light[a][i].r * kColumn, l.g + light[a][i].g * kColumn, l.b + light[a][i].b * kColumn};
                    }
                    covered = std::max(covered, sum);
                    if (bright > most) {
                        most = bright;
                        glow = l;
                    }
                }
                const auto byte = [](f32 v) { return static_cast<u32>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
                const u32 alpha = std::max(byte(covered), 1u);
                out.albedo[to] = byte(std::sqrt(color.r / weight)) | (byte(std::sqrt(color.g / weight)) << 8) | (byte(std::sqrt(color.b / weight)) << 16) | (alpha << 24);
                const f32 per = 255.0f / static_cast<f32>(alpha); // emission times coverage is what it gives
                out.emission[to] = PackSharedExponent({glow.r * per, glow.g * per, glow.b * per});
            }
        }
    }
    out.empty = std::all_of(out.albedo.begin(), out.albedo.end(), [](u32 v) { return v == 0; });
    out.glows = std::any_of(out.emission.begin(), out.emission.end(), [](u32 v) { return v != 0; });
}

void BuildLightCells(const ChunkNeighborhood& neighborhood, std::span<const LightMaterial> materials, ChunkLightCells& out) {
    out.empty = neighborhood.CenterIsEmpty();
    out.glows = false;
    if (out.empty) {
        out.albedo.fill(0);
        out.emission.fill(0);
        return;
    }
    // Cells filled with one material are the common case (walls, ground): compute each once.
    const Voxel* voxels = neighborhood.Data();
    constexpr size_t kRow = static_cast<size_t>(ChunkNeighborhood::kPaddedEdge);
    MaterialId fullMaterial = kAirMaterial;
    u32 fullAlbedo = 0, fullEmission = 0;

    size_t index = 0;
    for (i32 cy = 0; cy < kLightCellsPerChunk; ++cy) {
        for (i32 cz = 0; cz < kLightCellsPerChunk; ++cz) {
            for (i32 cx = 0; cx < kLightCellsPerChunk; ++cx, ++index) {
                const Voxel* corner = voxels + ChunkNeighborhood::PaddedIndex(cx * kLightCellVoxels, cy * kLightCellVoxels,
                                                                              cz * kLightCellVoxels);
                const MaterialId first = corner->material;
                bool uniform = true;
                for (size_t y = 0; y < static_cast<size_t>(kLightCellVoxels) && uniform; ++y) {
                    for (size_t z = 0; z < static_cast<size_t>(kLightCellVoxels) && uniform; ++z) {
                        const Voxel* row = corner + (y * kRow + z) * kRow;
                        uniform = std::all_of(row, row + kLightCellVoxels, [first](Voxel v) { return v.material == first; });
                    }
                }
                if (uniform && first == kAirMaterial) {
                    out.albedo[index] = 0;
                    out.emission[index] = 0;
                    continue;
                }
                if (uniform && first == fullMaterial) {
                    out.albedo[index] = fullAlbedo;
                    out.emission[index] = fullEmission;
                    continue;
                }

                u32 alongX = 0, alongY = 0, alongZ = 0; // one bit per column of 4 voxels
                u32 solid = 0;
                LinearColor color{0, 0, 0}, glow{0, 0, 0};
                for (i32 y = 0; y < kLightCellVoxels; ++y) {
                    for (i32 z = 0; z < kLightCellVoxels; ++z) {
                        for (i32 x = 0; x < kLightCellVoxels; ++x) {
                            const MaterialId id = neighborhood.At(cx * kLightCellVoxels + x, cy * kLightCellVoxels + y,
                                                                  cz * kLightCellVoxels + z).material;
                            if (id == kAirMaterial) {
                                continue;
                            }
                            ++solid;
                            alongX |= 1u << (y * 4 + z);
                            alongY |= 1u << (z * 4 + x);
                            alongZ |= 1u << (y * 4 + x);
                            const LightMaterial m = id < materials.size() ? materials[id] : LightMaterial{{0.5f, 0.5f, 0.5f}};
                            color.r += m.color.r;
                            color.g += m.color.g;
                            color.b += m.color.b;
                            glow.r += m.color.r * m.emissive;
                            glow.g += m.color.g * m.emissive;
                            glow.b += m.color.b * m.emissive;
                        }
                    }
                }
                if (solid == 0) {
                    out.albedo[index] = 0;
                    out.emission[index] = 0;
                    continue;
                }
                const f32 n = 1.0f / static_cast<f32>(solid);
                const auto byte = [](f32 v) { return static_cast<u32>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
                const i32 cover = std::max({std::popcount(alongX), std::popcount(alongY), std::popcount(alongZ)});
                out.albedo[index] = byte(std::sqrt(color.r * n)) | (byte(std::sqrt(color.g * n)) << 8) |
                                    (byte(std::sqrt(color.b * n)) << 16) | (byte(static_cast<f32>(cover) / 16.0f) << 24);
                out.emission[index] = PackSharedExponent({glow.r * n, glow.g * n, glow.b * n});
                out.glows |= out.emission[index] != 0;
                if (uniform) {
                    fullMaterial = first;
                    fullAlbedo = out.albedo[index];
                    fullEmission = out.emission[index];
                }
            }
        }
    }
}

} // namespace nova::voxel
