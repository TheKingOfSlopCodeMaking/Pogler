#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "Graphics/Camera.h"

using namespace DirectX;
using Catch::Approx;
using nova::Camera;

namespace {

// Projects a world-space point and returns (ndc.x, ndc.y, depth).
XMFLOAT3 Project(const Camera& camera, XMFLOAT3 world) {
    const XMVECTOR clip = XMVector4Transform(XMVectorSet(world.x, world.y, world.z, 1.0f), camera.ViewProjectionMatrix());
    XMFLOAT4 c;
    XMStoreFloat4(&c, clip);
    return {c.x / c.w, c.y / c.w, c.z / c.w};
}

} // namespace

TEST_CASE("Default camera looks down +Z with +X to the right", "[graphics][camera]") {
    Camera camera;
    const XMFLOAT3 f = camera.Forward();
    const XMFLOAT3 r = camera.Right();
    CHECK(f.x == Approx(0.0f).margin(1e-6));
    CHECK(f.y == Approx(0.0f).margin(1e-6));
    CHECK(f.z == Approx(1.0f));
    CHECK(r.x == Approx(1.0f));
    CHECK(r.z == Approx(0.0f).margin(1e-6));
}

TEST_CASE("Positive yaw turns right, positive pitch looks up", "[graphics][camera]") {
    Camera camera;
    camera.SetYawPitch(XM_PIDIV2, 0.0f);
    CHECK(camera.Forward().x == Approx(1.0f));
    CHECK(camera.Forward().z == Approx(0.0f).margin(1e-6));

    camera.SetYawPitch(0.0f, XMConvertToRadians(30.0f));
    CHECK(camera.Forward().y == Approx(0.5f));
}

TEST_CASE("Pitch is clamped short of straight up/down and yaw wraps", "[graphics][camera]") {
    Camera camera;
    camera.SetYawPitch(0.0f, 10.0f);
    CHECK(camera.Pitch() == Approx(Camera::kMaxPitch));
    camera.SetYawPitch(0.0f, -10.0f);
    CHECK(camera.Pitch() == Approx(-Camera::kMaxPitch));

    camera.SetYawPitch(XM_2PI + 0.25f, 0.0f);
    CHECK(camera.Yaw() == Approx(0.25f));
}

TEST_CASE("MoveLocal moves along camera axes and world up", "[graphics][camera]") {
    Camera camera;
    camera.SetYawPitch(XM_PIDIV2, 0.0f); // facing +X, so right is -Z
    camera.MoveLocal(2.0f, 1.0f, 3.0f);
    const XMFLOAT3 p = camera.Position();
    CHECK(p.x == Approx(3.0f));
    CHECK(p.y == Approx(1.0f));
    CHECK(p.z == Approx(-2.0f));
}

TEST_CASE("Reversed-Z infinite projection maps near to 1 and far toward 0", "[graphics][camera]") {
    Camera camera;
    camera.SetPerspective(XMConvertToRadians(70.0f), 16.0f / 9.0f, 0.01f);

    const XMFLOAT3 atNear = Project(camera, {0.0f, 0.0f, 0.01f});
    CHECK(atNear.z == Approx(1.0f));
    CHECK(atNear.x == Approx(0.0f).margin(1e-6));
    CHECK(atNear.y == Approx(0.0f).margin(1e-6));

    const float d1 = Project(camera, {0.0f, 0.0f, 1.0f}).z;
    const float d2 = Project(camera, {0.0f, 0.0f, 100.0f}).z;
    const float d3 = Project(camera, {0.0f, 0.0f, 100000.0f}).z;
    CHECK(d1 == Approx(0.01f));
    CHECK(d1 > d2);
    CHECK(d2 > d3);
    CHECK(d3 > 0.0f); // infinite far plane: never clipped
}

TEST_CASE("Projection respects the vertical field of view", "[graphics][camera]") {
    Camera camera;
    camera.SetPerspective(XM_PIDIV2, 1.0f, 0.01f); // 90 degrees: top edge at y == z
    const XMFLOAT3 top = Project(camera, {0.0f, 5.0f, 5.0f});
    CHECK(top.y == Approx(1.0f));
    const XMFLOAT3 right = Project(camera, {5.0f, 0.0f, 5.0f});
    CHECK(right.x == Approx(1.0f));
}

TEST_CASE("View matrix moves the camera to the origin", "[graphics][camera]") {
    Camera camera;
    camera.SetPosition({3.0f, 4.0f, 5.0f});
    camera.SetYawPitch(0.7f, -0.3f);
    XMFLOAT3 local;
    XMStoreFloat3(&local, XMVector3TransformCoord(XMVectorSet(3.0f, 4.0f, 5.0f, 1.0f), camera.ViewMatrix()));
    CHECK(local.x == Approx(0.0f).margin(1e-5));
    CHECK(local.y == Approx(0.0f).margin(1e-5));
    CHECK(local.z == Approx(0.0f).margin(1e-5));
}

TEST_CASE("A ray through a point of the picture leads back to it", "[graphics][camera]") {
    Camera camera;
    camera.SetPosition({1.0f, 2.0f, 3.0f});
    camera.SetYawPitch(0.7f, -0.4f);
    for (const auto& [x, y] : {std::pair{0.0f, 0.0f}, std::pair{-0.8f, 0.6f}, std::pair{0.9f, -0.9f}}) {
        const XMFLOAT3 d = camera.RayThrough(x, y);
        const XMFLOAT3 ndc = Project(camera, {1.0f + d.x * 5.0f, 2.0f + d.y * 5.0f, 3.0f + d.z * 5.0f});
        CHECK(ndc.x == Approx(x).margin(1e-4));
        CHECK(ndc.y == Approx(y).margin(1e-4));
    }
}
