#include "Graphics/FlyCameraController.h"

#include <algorithm>
#include <cmath>

namespace nova {

FlyCameraController::FlyCameraController(const Settings& settings) : m_settings(settings), m_speed(settings.moveSpeed) {}

void FlyCameraController::Update(Camera& camera, const CameraControlInput& input, f32 deltaSeconds) {
    if (input.speedSteps != 0.0f) {
        m_speed = std::clamp(m_speed * std::pow(m_settings.speedStepFactor, input.speedSteps), m_settings.minSpeed,
                             m_settings.maxSpeed);
    }

    camera.AddYawPitch(input.yawDelta, input.pitchDelta);

    f32 right = std::clamp(input.moveRight, -1.0f, 1.0f);
    f32 up = std::clamp(input.moveUp, -1.0f, 1.0f);
    f32 forward = std::clamp(input.moveForward, -1.0f, 1.0f);

    // Diagonal movement must not be faster than straight movement.
    const f32 lengthSq = right * right + up * up + forward * forward;
    if (lengthSq > 1.0f) {
        const f32 inv = 1.0f / std::sqrt(lengthSq);
        right *= inv;
        up *= inv;
        forward *= inv;
    }

    const f32 distance = m_speed * (input.boost ? m_settings.boostMultiplier : 1.0f) * deltaSeconds;
    camera.MoveLocal(right * distance, up * distance, forward * distance);
}

} // namespace nova
