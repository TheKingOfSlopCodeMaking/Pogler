#include "Runtime/PlacedModels.h"

#include <algorithm>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>

#include "Core/Log.h"
#include "Interop/ModelFile.h"

namespace nova {
namespace {

constexpr const char* kHeader = "NOVA-MODELS 1";

std::string Utf8(const std::filesystem::path& path) {
    const std::u8string text = path.u8string();
    return {text.begin(), text.end()};
}

} // namespace

Result<PlacedModels::Placed> PlacedModels::Open(const std::filesystem::path& path, voxel::MaterialRegistry& materials) const {
    for (const Placed& p : m_models) {
        if (p.path == path) {
            return Placed{path, p.model, p.ids, {}, 0}; // several copies share the voxels
        }
    }
    auto model = interop::LoadModel(path);
    if (!model) {
        return std::unexpected(model.error());
    }
    auto ids = voxel::RegisterModelPalette(materials, *model);
    if (!ids) {
        return std::unexpected(ids.error());
    }
    return Placed{path, std::make_shared<const voxel::VoxelModel>(std::move(*model)), std::move(*ids), {}, 0};
}

Result<void> PlacedModels::Add(const std::filesystem::path& path, i32 x, i32 z, const GroundHeight& ground,
                               voxel::MaterialRegistry& materials) {
    std::error_code ec;
    const std::filesystem::path absolute = std::filesystem::absolute(path, ec);
    auto placed = Open(ec ? path : absolute, materials);
    if (!placed) {
        return std::unexpected(placed.error());
    }
    const i32 w = static_cast<i32>(placed->model->size[0]), d = static_cast<i32>(placed->model->size[2]);
    placed->origin = {x - w / 2, 0, z - d / 2};
    i32 highest = std::numeric_limits<i32>::min(), lowest = std::numeric_limits<i32>::max();
    for (i32 dz = 0; dz <= d; dz += std::max(1, std::min(8, d))) {
        for (i32 dx = 0; dx <= w; dx += std::max(1, std::min(8, w))) {
            const i32 h = ground(placed->origin.x + dx, placed->origin.z + dz);
            highest = std::max(highest, h);
            lowest = std::min(lowest, h);
        }
    }
    placed->origin.y = highest + 1;
    placed->lowestGround = lowest - 8; // the samples may miss the very lowest spot
    for (const Placed& p : m_models) {
        if (p.path == placed->path && p.origin == placed->origin) {
            return {}; // already there (from the saved list)
        }
    }
    NOVA_LOG_INFO("Placed {} at voxel ({}, {}, {})", placed->path.string(), placed->origin.x, placed->origin.y, placed->origin.z);
    m_models.push_back(std::move(*placed));
    return {};
}

Result<void> PlacedModels::AddAt(const std::filesystem::path& path, voxel::VoxelCoord base, voxel::MaterialRegistry& materials) {
    auto placed = Open(path, materials);
    if (!placed) {
        return std::unexpected(placed.error());
    }
    placed->origin = {base.x - static_cast<i32>(placed->model->size[0]) / 2, base.y,
                      base.z - static_cast<i32>(placed->model->size[2]) / 2};
    placed->lowestGround = base.y;
    m_models.push_back(std::move(*placed));
    return {};
}

Result<void> PlacedModels::Load(const std::filesystem::path& list, voxel::MaterialRegistry& materials, bool onlyMaterials) {
    std::ifstream in(list, std::ios::binary);
    if (!in) {
        return {};
    }
    std::string line;
    if (!std::getline(in, line) || line != kHeader) {
        return MakeError("{} is not a list of placed models", list.string());
    }
    while (std::getline(in, line)) {
        if (line.starts_with("material ")) {
            const auto color = voxel::ParseModelMaterialName(std::string_view(line).substr(9));
            if (!color) {
                return MakeError("{}: {}", list.string(), color.error().message);
            }
            if (const auto id = voxel::RegisterModelColor(materials, *color); !id) {
                return std::unexpected(id.error());
            }
        } else if (line.starts_with("model ") && onlyMaterials) {
            continue;
        } else if (line.starts_with("model ")) {
            std::istringstream fields(line.substr(6));
            voxel::VoxelCoord origin;
            i32 lowest = 0;
            std::string path;
            if (!(fields >> origin.x >> origin.y >> origin.z >> lowest) || !std::getline(fields >> std::ws, path)) {
                return MakeError("{}: cannot read '{}'", list.string(), line);
            }
            auto placed = Open(std::filesystem::path(std::u8string(path.begin(), path.end())), materials);
            if (!placed) {
                NOVA_LOG_WARN("A model of the saved world is left out: {}", placed.error().message);
                continue;
            }
            placed->origin = origin;
            placed->lowestGround = lowest;
            m_models.push_back(std::move(*placed));
        } else if (!line.empty()) {
            return MakeError("{}: cannot read '{}'", list.string(), line);
        }
    }
    return {};
}

Result<void> PlacedModels::Save(const std::filesystem::path& list, const voxel::MaterialRegistry& materials) const {
    std::ofstream out(list, std::ios::binary | std::ios::trunc);
    out << kHeader << '\n';
    for (size_t id = 0; id < materials.Count(); ++id) {
        // Only the materials models brought along have such names.
        const voxel::MaterialDesc* m = materials.Find(static_cast<voxel::MaterialId>(id));
        if (m && voxel::ParseModelMaterialName(m->name)) {
            out << "material " << m->name << '\n';
        }
    }
    for (const Placed& p : m_models) {
        out << "model " << p.origin.x << ' ' << p.origin.y << ' ' << p.origin.z << ' ' << p.lowestGround << ' ' << Utf8(p.path) << '\n';
    }
    out.flush();
    return out ? Result<void>{} : MakeError("cannot write {}", list.string());
}

i32 PlacedModels::TopVoxel() const {
    i32 top = std::numeric_limits<i32>::min();
    for (const Placed& p : m_models) {
        top = std::max(top, p.origin.y + static_cast<i32>(p.model->size[1]));
    }
    return top;
}

bool PlacedModels::Stamp(voxel::ChunkCoord coord, std::span<voxel::MaterialId> buffer) const {
    const voxel::VoxelCoord chunk = voxel::ChunkOrigin(coord);
    bool any = false;
    for (const Placed& p : m_models) {
        any |= voxel::StampModel(*p.model, p.ids, p.origin, coord, buffer);
        if (chunk.y >= p.origin.y || chunk.y + voxel::kChunkEdge <= p.lowestGround) {
            continue;
        }
        const i32 x1 = std::min(chunk.x + voxel::kChunkEdge, p.origin.x + static_cast<i32>(p.model->size[0]));
        const i32 z1 = std::min(chunk.z + voxel::kChunkEdge, p.origin.z + static_cast<i32>(p.model->size[2]));
        const i32 y1 = std::min(chunk.y + voxel::kChunkEdge, p.origin.y);
        for (i32 z = std::max(chunk.z, p.origin.z); z < z1; ++z) {
            for (i32 x = std::max(chunk.x, p.origin.x); x < x1; ++x) {
                if (p.model->voxels[p.model->Index(static_cast<u32>(x - p.origin.x), 0, static_cast<u32>(z - p.origin.z))] == 0) {
                    continue;
                }
                for (i32 y = std::max(chunk.y, p.lowestGround); y < y1; ++y) {
                    voxel::MaterialId& to = buffer[static_cast<size_t>(
                        (x - chunk.x) + voxel::kChunkEdge * ((z - chunk.z) + voxel::kChunkEdge * (y - chunk.y)))];
                    if (to == voxel::kAirMaterial) {
                        to = voxel::materials::Stone;
                        any = true;
                    }
                }
            }
        }
    }
    return any;
}

} // namespace nova
