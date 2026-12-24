#pragma once

#include <memory>

#include "Core/Error.h"

namespace nova {

// Owns SDL's global state (SDL_Init / SDL_Quit). Exactly one instance should exist, and it
// must outlive every Window.
class PlatformContext {
public:
    static Result<std::unique_ptr<PlatformContext>> Create();
    ~PlatformContext();

    PlatformContext(const PlatformContext&) = delete;
    PlatformContext& operator=(const PlatformContext&) = delete;

private:
    PlatformContext() = default;
};

} // namespace nova
