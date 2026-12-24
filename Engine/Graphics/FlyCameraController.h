#pragma once

#include "Core/Types.h"
#include "Graphics/Camera.h"

namespace nova {

// Device-independent camera intent for one frame. The runtime fills it from keyboard and
// mouse (or a gamepad later); the controller never touches the input system directly.
struct CameraControlInput {
    f32 moveForward = 0.0f; // -1..1
    f32 moveRight = 0.0f;   // -1..1
    f32 moveUp = 0.0f;      // -1..1 (world up)
    f32 yawDelta = 0.0f;    // radians this frame
    f32 pitchDelta = 0.0f;  // radians this frame
    f32 speedSteps = 0.0f;  // +n faster / -n slower (mouse wheel notches)
    bool boost = false;     // temporary speed multiplier
};

// Free-flying editor-style camera.
class FlyCameraController {
public:
    struct Settings {
        f32 moveSpeed = 3.0f; // meters per second (120 voxels/s at 2.5 cm)
        f32 boostMultiplier = 4.0f;
        f32 speedStepFactor = 1.2f;
        f32 minSpeed = 0.1f;
        f32 maxSpeed = 200.0f;
    };

    FlyCameraController() = default;
    explicit FlyCameraController(const Settings& settings);

    void Update(Camera& camera, const CameraControlInput& input, f32 deltaSeconds);

    [[nodiscard]] f32 MoveSpeed() const { return m_speed; }
    void SetMoveSpeed(f32 metersPerSecond) { m_speed = metersPerSecond; }
    [[nodiscard]] const Settings& GetSettings() const { return m_settings; }

private:
    Settings m_settings{};
    f32 m_speed = m_settings.moveSpeed;
};

} // namespace nova
