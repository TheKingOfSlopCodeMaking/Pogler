#include "Voxel/Model.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

namespace nova::voxel {

u64 VoxelModel::SolidCount() const {
    return static_cast<u64>(std::count_if(voxels.begin(), voxels.end(), [](u8 v) { return v != 0; }));
}

LinearColor ToLinear(const std::array<u8, 3>& srgb) {
    const auto channel = [](u8 v) {
        const f32 c = static_cast<f32>(v) / 255.0f;
        return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
    };
    return {channel(srgb[0]), channel(srgb[1]), channel(srgb[2])};
}

std::array<u8, 3> ToSrgb(const LinearColor& linear) {
    const auto channel = [](f32 c) {
        c = std::clamp(c, 0.0f, 1.0f);
        const f32 s = c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
        return static_cast<u8>(std::lround(s * 255.0f));
    };
    return {channel(linear.r), channel(linear.g), channel(linear.b)};
}

std::string ModelMaterialName(const ModelColor& color) {
    return std::format("#{:02x}{:02x}{:02x} {} e{:.3g} g{:.3g} n{:.3g}", color.rgb[0], color.rgb[1], color.rgb[2],
                       color.base, color.emissive, color.gloss, color.grain);
}

Result<ModelColor> ParseModelMaterialName(std::string_view name) {
    const auto bad = [&] { return MakeError("'{}' does not describe a model material", name); };
    std::vector<std::string_view> parts;
    for (size_t at = 0; at <= name.size();) {
        const size_t end = std::min(name.find(' ', at), name.size());
        parts.push_back(name.substr(at, end - at));
        at = end + 1;
    }
    if (parts.size() != 5 || parts[0].size() != 7 || parts[0][0] != '#') {
        return bad();
    }
    ModelColor color;
    color.name = name;
    color.base = parts[1];
    for (size_t i = 0; i < 3; ++i) {
        const char* from = parts[0].data() + 1 + i * 2;
        if (const auto r = std::from_chars(from, from + 2, color.rgb[i], 16); r.ec != std::errc{} || r.ptr != from + 2) {
            return bad();
        }
    }
    f32* const values[] = {&color.emissive, &color.gloss, &color.grain};
    for (size_t i = 0; i < 3; ++i) {
        const std::string_view p = parts[i + 2];
        if (p.size() < 2 || p[0] != "egn"[i]) {
            return bad();
        }
        const auto r = std::from_chars(p.data() + 1, p.data() + p.size(), *values[i]);
        if (r.ec != std::errc{} || r.ptr != p.data() + p.size() || !std::isfinite(*values[i])) {
            return bad();
        }
    }
    return color;
}

Result<MaterialId> RegisterModelColor(MaterialRegistry& materials, const ModelColor& color) {
    const std::string name = ModelMaterialName(color);
    if (const auto existing = materials.FindByName(name)) {
        return *existing;
    }
    const MaterialDesc* base = nullptr;
    for (const MaterialDesc& m : ModelBaseMaterials()) {
        base = m.name == color.base ? &m : base;
    }
    if (const auto id = materials.FindByName(color.base); !base && id && *id != kAirMaterial) {
        base = materials.Find(*id);
    }
    if (!base) {
        return MakeError("model color '{}': there is no material '{}' to be based on", color.name, color.base);
    }
    MaterialDesc desc = *base;
    desc.name = name;
    desc.baseColor = ToLinear(color.rgb);
    desc.emissive = color.emissive;
    desc.gloss = color.gloss;
    desc.grain = color.grain;
    return materials.Register(std::move(desc));
}

Result<std::vector<MaterialId>> RegisterModelPalette(MaterialRegistry& materials, const VoxelModel& model) {
    std::vector<MaterialId> ids{kAirMaterial};
    for (const ModelColor& color : model.palette) {
        const auto id = RegisterModelColor(materials, color);
        if (!id) {
            return std::unexpected(id.error());
        }
        ids.push_back(*id);
    }
    return ids;
}

bool StampModel(const VoxelModel& model, std::span<const MaterialId> ids, VoxelCoord origin, ChunkCoord coord,
                std::span<MaterialId> materials) {
    const VoxelCoord chunk = ChunkOrigin(coord);
    const auto range = [](i32 chunkMin, i32 modelMin, u32 size) {
        return std::pair{std::max(chunkMin, modelMin), std::min(chunkMin + kChunkEdge, modelMin + static_cast<i32>(size))};
    };
    const auto [x0, x1] = range(chunk.x, origin.x, model.size[0]);
    const auto [y0, y1] = range(chunk.y, origin.y, model.size[1]);
    const auto [z0, z1] = range(chunk.z, origin.z, model.size[2]);
    if (x0 >= x1) {
        return false;
    }
    bool any = false;
    for (i32 y = y0; y < y1; ++y) {
        for (i32 z = z0; z < z1; ++z) {
            const u8* from = &model.voxels[model.Index(static_cast<u32>(x0 - origin.x), static_cast<u32>(y - origin.y),
                                                       static_cast<u32>(z - origin.z))];
            MaterialId* to = &materials[static_cast<size_t>((x0 - chunk.x) + kChunkEdge * ((z - chunk.z) + kChunkEdge * (y - chunk.y)))];
            for (i32 x = x0; x < x1; ++x, ++from, ++to) {
                if (*from != 0) {
                    *to = ids[*from];
                    any = true;
                }
            }
        }
    }
    return any;
}

DetachedCluster CutFromModel(const VoxelModel& model, std::span<const MaterialId> ids, const std::array<i32, 3>& min,
                             const std::array<i32, 3>& max) {
    DetachedCluster grid;
    for (size_t a = 0; a < 3; ++a) {
        grid.size[a] = std::max(0, std::min(max[a], static_cast<i32>(model.size[a])) - min[a]);
    }
    grid.materials.assign(static_cast<size_t>(grid.size[0]) * static_cast<size_t>(grid.size[1]) * static_cast<size_t>(grid.size[2]),
                          kAirMaterial);
    for (i32 y = 0; y < grid.size[1]; ++y) {
        for (i32 z = 0; z < grid.size[2]; ++z) {
            for (i32 x = 0; x < grid.size[0]; ++x) {
                const u8 v = model.voxels[model.Index(static_cast<u32>(min[0] + x), static_cast<u32>(min[1] + y),
                                                      static_cast<u32>(min[2] + z))];
                if (v != 0) {
                    grid.materials[grid.Index(x, y, z)] = ids[v];
                    ++grid.voxelCount;
                }
            }
        }
    }
    return grid;
}

} // namespace nova::voxel
