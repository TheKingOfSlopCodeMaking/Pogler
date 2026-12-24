#include "Runtime/ModelStudio.h"

#include <algorithm>
#include <cmath>

#include "Core/Log.h"
#include "Core/Time.h"
#include "Interop/ModelFile.h"
#include "Voxel/VoxelWorld.h"

namespace nova {
namespace {

constexpr f64 kCheckSeconds = 0.5;
constexpr i32 kFloorDepth = 16; // voxels

bool IsScript(const std::filesystem::path& path) {
    return path.extension() == ".rhai";
}

} // namespace

Result<std::unique_ptr<ModelStudio>> ModelStudio::Open(const std::filesystem::path& path,
                                                       voxel::MaterialRegistry& materials) {
    Stopwatch clock;
    voxel::VoxelModel model;
    if (path.extension() == ".nvm" && !std::filesystem::exists(path)) {
        model.size = {128, 128, 128};
        model.voxels.assign(size_t{128} * 128 * 128, 0);
        model.palette = {{"stone", "masonry", {176, 164, 138}},     {"dark stone", "masonry", {96, 90, 82}},
                         {"wood", "wood", {122, 78, 44}},           {"gold", "metal", {214, 160, 52}, 0.0f, 0.6f},
                         {"grass", "wood", {92, 128, 52}},          {"red", "masonry", {170, 40, 36}},
                         {"lamp", "masonry", {255, 196, 104}, 6.0f, 0.0f, 0.0f},
                         {"neon", "masonry", {40, 220, 255}, 5.0f, 0.0f, 0.0f}};
        model.views = {{"start", {-60.0f, 110.0f, -90.0f}, {64.0f, 30.0f, 64.0f}}};
        NOVA_LOG_INFO("Studio: {} does not exist yet, starting empty", path.string());
    } else {
        auto loaded = interop::LoadModel(path);
        if (!loaded) {
            return std::unexpected(loaded.error());
        }
        model = std::move(*loaded);
    }
    auto ids = voxel::RegisterModelPalette(materials, model);
    if (!ids) {
        return std::unexpected(ids.error());
    }
    // The floor carries any load, like natural ground.
    voxel::MaterialId floor = 0;
    if (const auto existing = materials.FindByName("studio floor")) {
        floor = *existing;
    } else {
        const auto added = materials.Register({.name = "studio floor", .baseColor = {0.16f, 0.16f, 0.17f}, .strength = 1.0f,
                                               .density = 2400.0f, .ground = true, .grain = 0.05f});
        if (!added) {
            return std::unexpected(added.error());
        }
        floor = *added;
    }

    auto studio = std::unique_ptr<ModelStudio>(new ModelStudio(std::move(model)));
    studio->m_path = path;
    studio->m_ids = std::move(*ids);
    studio->m_floor = floor;
    studio->m_sourceTime = studio->NewestSource();
    const voxel::VoxelModel& m = studio->m_model;
    NOVA_LOG_INFO("Studio: {} | {} x {} x {} voxels ({:.1f} x {:.1f} x {:.1f} m), {} solid, {} colors, {} views, {:.0f} ms",
                  path.string(), m.size[0], m.size[1], m.size[2], static_cast<f32>(m.size[0]) * voxel::kDefaultVoxelSize,
                  static_cast<f32>(m.size[1]) * voxel::kDefaultVoxelSize, static_cast<f32>(m.size[2]) * voxel::kDefaultVoxelSize,
                  m.SolidCount(), m.palette.size(), m.views.size(), clock.Elapsed() * 1000.0);
    return studio;
}

ModelStudio::~ModelStudio() {
    if (m_rebuild) {
        m_jobs->Wait(m_rebuild->handle);
    }
}

std::filesystem::file_time_type ModelStudio::NewestSource() const {
    std::filesystem::file_time_type newest{};
    if (!IsScript(m_path)) {
        return newest;
    }
    std::error_code ec;
    const std::filesystem::path folder = m_path.has_parent_path() ? m_path.parent_path() : std::filesystem::path(".");
    for (const auto& entry : std::filesystem::directory_iterator(folder, ec)) {
        std::error_code ignored;
        if (IsScript(entry.path())) {
            newest = std::max(newest, entry.last_write_time(ignored));
        }
    }
    return newest;
}

ChunkGenerator ModelStudio::Generator() const {
    // A private copy: jobs read it while the editor changes m_model. Everything is loaded once
    // and never unloaded (see Streaming()), so later changes only go through the world.
    auto model = std::make_shared<const voxel::VoxelModel>(m_model);
    return [model, ids = m_ids, floor = m_floor](voxel::ChunkCoord coord) -> std::unique_ptr<voxel::Chunk> {
        thread_local std::vector<voxel::MaterialId> buffer;
        buffer.assign(static_cast<size_t>(voxel::kChunkVolume), voxel::kAirMaterial);
        const i32 bottom = voxel::ChunkOrigin(coord).y;
        const i32 layer = voxel::kChunkEdge * voxel::kChunkEdge;
        bool any = false;
        for (i32 y = 0; y < voxel::kChunkEdge; ++y) {
            if (bottom + y < 0 && bottom + y >= -kFloorDepth) {
                std::fill_n(buffer.begin() + y * layer, layer, floor);
                any = true;
            }
        }
        any |= voxel::StampModel(*model, ids, {0, 0, 0}, coord, buffer);
        return any ? std::make_unique<voxel::Chunk>(voxel::Chunk::FromMaterials(buffer)) : nullptr;
    };
}

StreamingSettings ModelStudio::Streaming() const {
    const auto chunks = [](u32 voxels) { return static_cast<i32>((voxels + voxel::kChunkEdge - 1) / voxel::kChunkEdge); };
    const i32 widest = std::max(chunks(m_model.size[0]), chunks(m_model.size[2]));
    // Loading is a circle around the camera, which may start outside the model or in a corner of it.
    return {.radiusChunks = std::min(widest * 3 / 2 + 12, 64),
            .unloadMarginChunks = 100'000,
            .minChunkY = -1,
            .maxChunkY = chunks(m_model.size[1]) + 1,
            .knownEmpty = [x = chunks(m_model.size[0]), z = chunks(m_model.size[2])](voxel::ChunkCoord c) {
                return c.y >= 0 && (c.x < 0 || c.z < 0 || c.x >= x || c.z >= z); // beside the model, above the floor
            },
            .exactMeters = 0.0f};
}

void ModelStudio::ShowBox(voxel::VoxelWorld& world, const voxel::ModelBox& box) const {
    if (box.IsEmpty()) {
        return;
    }
    world.EditBox({box.min[0], box.min[1], box.min[2]}, {box.max[0], box.max[1], box.max[2]}, true,
                  [this](voxel::VoxelCoord v, voxel::Voxel) {
                      const u8 value = m_model.voxels[m_model.Index(static_cast<u32>(v.x), static_cast<u32>(v.y), static_cast<u32>(v.z))];
                      return voxel::Voxel{m_ids[value]};
                  });
}

void ModelStudio::PushEdits(voxel::VoxelWorld& world) {
    ShowBox(world, m_editor.TakeChanged());
}

bool ModelStudio::Update(f64 deltaSeconds, jobs::JobSystem& jobs, voxel::MaterialRegistry& materials,
                         voxel::VoxelWorld& world) {
    if (m_rebuild) {
        if (!m_rebuild->handle.IsComplete()) {
            return false;
        }
        Result<voxel::VoxelModel> built = std::move(*m_rebuild->result);
        m_rebuild.reset();
        if (!built) {
            m_lastError = built.error().message;
            NOVA_LOG_ERROR("Studio: {}", m_lastError);
            return false;
        }
        auto ids = voxel::RegisterModelPalette(materials, *built);
        if (!ids) {
            m_lastError = ids.error().message;
            NOVA_LOG_ERROR("Studio: {}", m_lastError);
            return false;
        }
        m_lastError.clear();
        const auto old = m_model.size;
        m_model = std::move(*built);
        m_ids = std::move(*ids);
        m_editor.ClearHistory();
        // Clear what a larger previous version leaves behind, then show the new one.
        if (old != m_model.size) {
            world.EditBox({0, 0, 0}, {static_cast<i32>(old[0]), static_cast<i32>(old[1]), static_cast<i32>(old[2])}, false,
                          [](voxel::VoxelCoord, voxel::Voxel) { return voxel::Voxel{}; });
        }
        ShowBox(world, {{0, 0, 0}, {static_cast<i32>(m_model.size[0]), static_cast<i32>(m_model.size[1]), static_cast<i32>(m_model.size[2])}});
        NOVA_LOG_INFO("Studio: rebuilt {} ({} solid voxels)", m_path.string(), m_model.SolidCount());
        return true;
    }
    m_untilCheck -= deltaSeconds;
    if (!m_reload && (m_untilCheck > 0.0 || !IsScript(m_path))) {
        return false;
    }
    m_untilCheck = kCheckSeconds;
    const auto newest = NewestSource();
    if (!m_reload && newest == m_sourceTime) {
        return false;
    }
    if (!m_reload && m_editor.Modified()) {
        m_lastError = "The script changed, but the model has unsaved clicked edits. Save them (as .nvm) or discard them.";
        return false;
    }
    m_reload = false;
    m_sourceTime = newest;
    m_jobs = &jobs;
    m_rebuild = std::make_unique<Rebuild>();
    m_rebuild->handle = jobs.Submit([task = m_rebuild.get(), path = m_path] { task->result = interop::LoadModel(path); });
    return false;
}

void ModelStudio::DiscardEdits() {
    std::error_code ec;
    if (std::filesystem::exists(m_path, ec)) {
        m_editor.MarkSaved();
        m_reload = true;
    }
}

void ModelStudio::Restore(voxel::VoxelWorld& world) const {
    // Debris-made holes in the floor and rubble above the model go too.
    const std::array<i32, 3> size{static_cast<i32>(m_model.size[0]), static_cast<i32>(m_model.size[1]), static_cast<i32>(m_model.size[2])};
    world.EditBox({-256, -kFloorDepth, -256}, {size[0] + 256, 0, size[2] + 256}, false,
                  [this](voxel::VoxelCoord, voxel::Voxel) { return voxel::Voxel{m_floor}; });
    ShowBox(world, {{0, 0, 0}, size});
}

Result<void> ModelStudio::Resize(const std::array<u32, 3>& size, voxel::VoxelWorld& world) {
    u64 volume = 1;
    for (const u32 edge : size) {
        if (edge < 1 || edge > 1024) {
            return MakeError("the edges of a model are 1 to 1024 voxels");
        }
        volume *= edge;
    }
    if (volume > 256ull * 1024 * 1024) {
        return MakeError("a model can have at most 256 million voxels");
    }
    const auto old = m_model.size;
    std::vector<u8> voxels(volume, 0);
    for (u32 y = 0; y < std::min(old[1], size[1]); ++y) {
        for (u32 z = 0; z < std::min(old[2], size[2]); ++z) {
            const auto from = m_model.voxels.begin() + static_cast<std::ptrdiff_t>(m_model.Index(0, y, z));
            std::copy_n(from, std::min(old[0], size[0]),
                        voxels.begin() + static_cast<std::ptrdiff_t>(size_t{size[0]} * (z + size_t{size[2]} * y)));
        }
    }
    world.EditBox({0, 0, 0}, {static_cast<i32>(old[0]), static_cast<i32>(old[1]), static_cast<i32>(old[2])}, false,
                  [](voxel::VoxelCoord, voxel::Voxel) { return voxel::Voxel{}; });
    m_model.size = size;
    m_model.voxels = std::move(voxels);
    m_editor.ClearHistory(); // its positions belong to the old size
    m_editor.MarkModified();
    ShowBox(world, {{0, 0, 0}, {static_cast<i32>(size[0]), static_cast<i32>(size[1]), static_cast<i32>(size[2])}});
    return {};
}

Result<void> ModelStudio::SetColor(size_t index, const voxel::ModelColor& color, voxel::MaterialRegistry& materials,
                                   voxel::VoxelWorld& world) {
    if (index > m_model.palette.size() || index >= 255) {
        return MakeError("a model can have at most 255 colors");
    }
    const auto id = voxel::RegisterModelColor(materials, color);
    if (!id) {
        return std::unexpected(id.error());
    }
    if (index == m_model.palette.size()) {
        m_model.palette.push_back(color);
        m_ids.push_back(*id);
        m_editor.MarkModified();
        return {};
    }
    m_editor.MarkModified();
    m_model.palette[index] = color;
    const voxel::MaterialId before = std::exchange(m_ids[index + 1], *id);
    if (before == *id) {
        return {};
    }
    world.EditBox({0, 0, 0}, {static_cast<i32>(m_model.size[0]), static_cast<i32>(m_model.size[1]), static_cast<i32>(m_model.size[2])}, false,
                  [&](voxel::VoxelCoord v, voxel::Voxel old) {
                      const u8 value = m_model.voxels[m_model.Index(static_cast<u32>(v.x), static_cast<u32>(v.y), static_cast<u32>(v.z))];
                      return value == index + 1 ? voxel::Voxel{*id} : old;
                  });
    return {};
}

Result<void> ModelStudio::Save() {
    std::filesystem::path to = m_path;
    to.replace_extension(".nvm");
    if (auto saved = interop::SaveModel(to, m_model); !saved) {
        return saved;
    }
    m_path = to;
    m_editor.MarkSaved();
    NOVA_LOG_INFO("Studio: saved {}", to.string());
    return {};
}

const voxel::ModelView* ModelStudio::FindView(std::string_view name) const {
    for (const voxel::ModelView& v : m_model.views) {
        if (v.name == name) {
            return &v;
        }
    }
    return m_model.views.empty() ? nullptr : &m_model.views.front();
}

} // namespace nova
