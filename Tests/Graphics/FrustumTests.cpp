#include <catch2/catch_test_macros.hpp>

#include "Graphics/Camera.h"
#include "Graphics/Frustum.h"

using namespace DirectX;
using nova::Aabb;
using nova::Camera;
using nova::Frustum;

namespace {

Aabb BoxAt(float x, float y, float z, float half = 0.5f) {
    return {{x - half, y - half, z - half}, {x + half, y + half, z + half}};
}

Frustum MakeFrustum(const Camera& camera) {
    return Frustum::FromViewProjection(camera.ViewProjectionMatrix());
}

} // namespace

TEST_CASE("Reversed-Z infinite frustum has five planes", "[graphics][frustum]") {
    Camera camera;
    CHECK(MakeFrustum(camera).PlaneCount() == 5);
}

TEST_CASE("Boxes in front are visible, behind and to the side are culled", "[graphics][frustum]") {
    Camera camera;
    camera.SetPerspective(XM_PIDIV2, 1.0f, 0.01f);
    const Frustum frustum = MakeFrustum(camera);

    CHECK(frustum.Intersects(BoxAt(0, 0, 5)));
    CHECK(frustum.Intersects(BoxAt(0, 0, 100000))); // no far plane
    CHECK_FALSE(frustum.Intersects(BoxAt(0, 0, -5)));
    CHECK_FALSE(frustum.Intersects(BoxAt(20, 0, 5)));  // right of a 90 degree view
    CHECK_FALSE(frustum.Intersects(BoxAt(0, -20, 5))); // below
    CHECK(frustum.Intersects(BoxAt(5, 0, 5, 1.0f)));   // straddles the right plane
}

TEST_CASE("Box around the camera is never culled", "[graphics][frustum]") {
    Camera camera;
    camera.SetYawPitch(1.3f, -0.4f);
    CHECK(MakeFrustum(camera).Intersects(BoxAt(0, 0, 0, 2.0f)));
}

TEST_CASE("Camera-relative frustum matches the absolute one after translation", "[graphics][frustum]") {
    Camera camera;
    camera.SetPosition({1000.0f, 50.0f, -2000.0f});
    camera.SetYawPitch(XM_PIDIV2, 0.0f); // looking down +X

    const Frustum absolute = MakeFrustum(camera);
    const Frustum relative = Frustum::FromViewProjection(camera.ViewProjectionCameraRelative());

    CHECK(absolute.Intersects(BoxAt(1010.0f, 50.0f, -2000.0f)));
    CHECK(relative.Intersects(BoxAt(10.0f, 0.0f, 0.0f)));
    CHECK_FALSE(absolute.Intersects(BoxAt(990.0f, 50.0f, -2000.0f)));
    CHECK_FALSE(relative.Intersects(BoxAt(-10.0f, 0.0f, 0.0f)));
}
