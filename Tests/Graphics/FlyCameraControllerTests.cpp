#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

#include "Graphics/FlyCameraController.h"

using Catch::Approx;
using nova::Camera;
using nova::CameraControlInput;
using nova::FlyCameraController;

TEST_CASE("Moving forward for one second covers moveSpeed meters", "[graphics][controller]") {
    Camera camera;
    FlyCameraController controller;
    CameraControlInput input;
    input.moveForward = 1.0f;

    controller.Update(camera, input, 1.0f);
    CHECK(camera.Position().z == Approx(controller.GetSettings().moveSpeed));
}

TEST_CASE("Boost multiplies speed", "[graphics][controller]") {
    Camera camera;
    FlyCameraController controller;
    CameraControlInput input;
    input.moveRight = 1.0f;
    input.boost = true;

    controller.Update(camera, input, 0.5f);
    const auto& s = controller.GetSettings();
    CHECK(camera.Position().x == Approx(s.moveSpeed * s.boostMultiplier * 0.5f));
}

TEST_CASE("Diagonal movement is normalized", "[graphics][controller]") {
    Camera camera;
    FlyCameraController controller;
    CameraControlInput input;
    input.moveForward = 1.0f;
    input.moveRight = 1.0f;

    controller.Update(camera, input, 1.0f);
    const auto p = camera.Position();
    CHECK(std::sqrt(p.x * p.x + p.z * p.z) == Approx(controller.GetSettings().moveSpeed));
}

TEST_CASE("Speed steps scale and clamp the move speed", "[graphics][controller]") {
    Camera camera;
    FlyCameraController controller;
    const float base = controller.MoveSpeed();

    CameraControlInput faster;
    faster.speedSteps = 1.0f;
    controller.Update(camera, faster, 0.0f);
    CHECK(controller.MoveSpeed() == Approx(base * controller.GetSettings().speedStepFactor));

    CameraControlInput huge;
    huge.speedSteps = 1000.0f;
    controller.Update(camera, huge, 0.0f);
    CHECK(controller.MoveSpeed() == Approx(controller.GetSettings().maxSpeed));

    CameraControlInput tiny;
    tiny.speedSteps = -1000.0f;
    controller.Update(camera, tiny, 0.0f);
    CHECK(controller.MoveSpeed() == Approx(controller.GetSettings().minSpeed));
}

TEST_CASE("Look deltas rotate the camera", "[graphics][controller]") {
    Camera camera;
    FlyCameraController controller;
    CameraControlInput input;
    input.yawDelta = 0.5f;
    input.pitchDelta = -0.25f;
    controller.Update(camera, input, 0.016f);
    CHECK(camera.Yaw() == Approx(0.5f));
    CHECK(camera.Pitch() == Approx(-0.25f));
}
