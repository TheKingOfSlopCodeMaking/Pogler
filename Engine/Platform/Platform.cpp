#include "Platform/Platform.h"

#include "Core/Log.h"

// We provide our own main(); tell SDL not to replace it.
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

namespace nova {

Result<std::unique_ptr<PlatformContext>> PlatformContext::Create() {
    SDL_SetMainReady();
    if (!SDL_Init(SDL_INIT_VIDEO)) {
        return MakeError("SDL_Init failed: {}", SDL_GetError());
    }

    const int version = SDL_GetVersion();
    const char* driver = SDL_GetCurrentVideoDriver();
    NOVA_LOG_INFO("SDL {}.{}.{} initialized (video driver: {})", SDL_VERSIONNUM_MAJOR(version),
                  SDL_VERSIONNUM_MINOR(version), SDL_VERSIONNUM_MICRO(version), driver ? driver : "unknown");

    return std::unique_ptr<PlatformContext>(new PlatformContext());
}

PlatformContext::~PlatformContext() {
    SDL_Quit();
}

} // namespace nova
