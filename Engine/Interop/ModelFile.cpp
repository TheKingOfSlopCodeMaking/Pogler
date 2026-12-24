#include "Interop/ModelFile.h"

#include <algorithm>
#include <cstring>
#include <memory>

#include <nova_ffi.h>

namespace nova::interop {
namespace {

struct Destroy {
    void operator()(NovaModel* m) const { nova_model_destroy(m); }
};
using Handle = std::unique_ptr<NovaModel, Destroy>;

std::string ToUtf8(const std::filesystem::path& path) {
    const std::u8string u8 = path.u8string();
    return {u8.begin(), u8.end()};
}

template <size_t N>
void CopyName(char (&to)[N], const std::string& from) {
    std::memcpy(to, from.data(), std::min(from.size(), N - 1)); // `to` is zeroed
}

template <size_t N, class T>
std::array<T, N> ToArray(const T (&from)[N]) {
    std::array<T, N> out;
    std::copy(std::begin(from), std::end(from), out.begin());
    return out;
}

} // namespace

Result<voxel::VoxelModel> LoadModel(const std::filesystem::path& path) {
    NovaModel* raw = nullptr;
    const NovaStatus status = nova_model_load(ToUtf8(path).c_str(), &raw);
    const Handle handle(raw);
    if (status != NOVA_STATUS_OK) {
        return MakeError("{}", raw ? nova_model_message(raw) : nova_ffi_status_string(status));
    }
    NovaModelInfo info{};
    if (const NovaStatus s = nova_model_info(raw, &info); s != NOVA_STATUS_OK) {
        return MakeError("nova_model_info failed: {}", nova_ffi_status_string(s));
    }
    voxel::VoxelModel model;
    model.size = ToArray(info.size);
    const NovaModelEnvironment& e = info.environment;
    model.environment = {.sunElevationDegrees = e.sun_elevation,
                         .sunAzimuthDegrees = e.sun_azimuth,
                         .sunIntensity = e.sun_intensity,
                         .skyIntensity = e.sky_intensity,
                         .fog = e.fog,
                         .exposure = e.exposure,
                         .bloom = e.bloom,
                         .horizon = ToArray(e.horizon),
                         .zenith = ToArray(e.zenith)};
    for (u32 i = 0; i < info.palette_count; ++i) {
        NovaModelColor c{};
        if (nova_model_color(raw, i, &c) != NOVA_STATUS_OK) {
            return MakeError("nova_model_color failed");
        }
        model.palette.push_back({c.name, c.base, ToArray(c.rgb), c.emissive, c.gloss, c.grain});
    }
    for (u32 i = 0; i < info.view_count; ++i) {
        NovaModelView v{};
        if (nova_model_view(raw, i, &v) != NOVA_STATUS_OK) {
            return MakeError("nova_model_view failed");
        }
        model.views.push_back({v.name, ToArray(v.position), ToArray(v.target)});
    }
    const u8* voxels = nova_model_voxels(raw);
    model.voxels.assign(voxels, voxels + size_t{model.size[0]} * model.size[1] * model.size[2]);
    return model;
}

Result<void> SaveModel(const std::filesystem::path& path, const voxel::VoxelModel& model) {
    if (model.voxels.size() != size_t{model.size[0]} * model.size[1] * model.size[2]) {
        return MakeError("the model's voxel count does not match its size");
    }
    const voxel::ModelEnvironment& e = model.environment;
    NovaModelInfo info{};
    std::copy(model.size.begin(), model.size.end(), info.size);
    info.palette_count = static_cast<u32>(model.palette.size());
    info.view_count = static_cast<u32>(model.views.size());
    info.environment = {.sun_elevation = e.sunElevationDegrees,
                        .sun_azimuth = e.sunAzimuthDegrees,
                        .sun_intensity = e.sunIntensity,
                        .sky_intensity = e.skyIntensity,
                        .fog = e.fog,
                        .exposure = e.exposure,
                        .bloom = e.bloom};
    std::copy(e.horizon.begin(), e.horizon.end(), info.environment.horizon);
    std::copy(e.zenith.begin(), e.zenith.end(), info.environment.zenith);
    std::vector<NovaModelColor> palette(model.palette.size());
    for (size_t i = 0; i < palette.size(); ++i) {
        const voxel::ModelColor& c = model.palette[i];
        CopyName(palette[i].name, c.name);
        CopyName(palette[i].base, c.base);
        palette[i].emissive = c.emissive;
        palette[i].gloss = c.gloss;
        palette[i].grain = c.grain;
        std::copy(c.rgb.begin(), c.rgb.end(), palette[i].rgb);
    }
    std::vector<NovaModelView> views(model.views.size());
    for (size_t i = 0; i < views.size(); ++i) {
        CopyName(views[i].name, model.views[i].name);
        std::copy(model.views[i].position.begin(), model.views[i].position.end(), views[i].position);
        std::copy(model.views[i].target.begin(), model.views[i].target.end(), views[i].target);
    }
    NovaModel* raw = nullptr;
    const NovaStatus status = nova_model_create(&info, palette.data(), views.data(), model.voxels.data(), &raw);
    const Handle handle(raw);
    if (status != NOVA_STATUS_OK) {
        return MakeError("nova_model_create failed: {}", nova_ffi_status_string(status));
    }
    if (const NovaStatus s = nova_model_save(raw, ToUtf8(path).c_str()); s != NOVA_STATUS_OK) {
        return MakeError("Saving the model failed: {}", s == NOVA_STATUS_IO_ERROR ? nova_model_message(raw) : nova_ffi_status_string(s));
    }
    return {};
}

} // namespace nova::interop
