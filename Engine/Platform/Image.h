#pragma once

#include <filesystem>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"

namespace nova {

// A picture in memory: 8-bit RGBA, rows from the top, no padding.
struct Image {
    u32 width = 0;
    u32 height = 0;
    std::vector<u8> rgba;

    [[nodiscard]] f32 Aspect() const { return static_cast<f32>(width) / static_cast<f32>(height); }
};

Result<Image> LoadPng(const std::filesystem::path& path);

} // namespace nova
