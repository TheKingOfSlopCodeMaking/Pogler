#pragma once

#include "Core/Types.h"

namespace nova {

// A picture on the screen: which one (Renderer::CreateImage) and where, in pixels from the top left.
struct ScreenImage {
    u32 image = 0;
    f32 x = 0.0f;
    f32 y = 0.0f;
    f32 width = 0.0f;
    f32 height = 0.0f;
    f32 brightness = 1.0f;
};

} // namespace nova
