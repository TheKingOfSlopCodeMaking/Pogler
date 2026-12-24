#include "Platform/Image.h"

#include <cstring>
#include <memory>
#include <string>

#include <SDL3/SDL.h>

namespace nova {

Result<Image> LoadPng(const std::filesystem::path& path) {
    using Surface = std::unique_ptr<SDL_Surface, decltype(&SDL_DestroySurface)>;
    const std::u8string name = path.u8string(); // SDL takes UTF-8 paths
    const Surface loaded(SDL_LoadPNG(reinterpret_cast<const char*>(name.c_str())), &SDL_DestroySurface);
    if (!loaded) {
        return MakeError("Cannot load the picture {}: {}", path.string(), SDL_GetError());
    }
    const Surface rgba(SDL_ConvertSurface(loaded.get(), SDL_PIXELFORMAT_RGBA32), &SDL_DestroySurface);
    if (!rgba || rgba->w <= 0 || rgba->h <= 0) {
        return MakeError("Cannot convert the picture {}: {}", path.string(), SDL_GetError());
    }
    Image image{.width = static_cast<u32>(rgba->w), .height = static_cast<u32>(rgba->h), .rgba = {}};
    const size_t row = size_t{image.width} * 4;
    image.rgba.resize(row * image.height);
    for (u32 y = 0; y < image.height; ++y) {
        std::memcpy(image.rgba.data() + row * y, static_cast<const u8*>(rgba->pixels) + static_cast<size_t>(rgba->pitch) * y, row);
    }
    return image;
}

} // namespace nova
