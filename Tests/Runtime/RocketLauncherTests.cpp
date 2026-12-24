#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

#include "Runtime/HeroRig.h"
#include "Runtime/PlayScript.h"
#include "Runtime/RocketLauncher.h"
#include "Runtime/Scene.h"

using namespace nova;
using namespace DirectX;
using Catch::Approx;

namespace {

f32 Distance(const XMFLOAT3& a, const XMFLOAT3& b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }

FireEffects Effects() { return FireEffects({10, 11, 12, 13, 14, 15, 16, 17}); }

HeroAction Aiming(f32 pitch, f32 sinceShot = 100.0f) {
    HeroAction a;
    a.launcher = true;
    a.lookPitch = pitch;
    a.sinceShot = sinceShot;
    return a;
}

const RocketFlight::FirstHit kNothing = [](const auto&, const auto&, f64) -> std::optional<voxel::RayHit> { return {}; };
const RocketFlight::WaterSurface kDry = [](f64, f64, f64) -> std::optional<f32> { return {}; };

} // namespace

TEST_CASE("Both hands hold the launcher, wherever it points", "[runtime][rocket]") {
    for (const f32 heading : {0.0f, 2.0f}) {
        XMFLOAT4 body;
        XMStoreFloat4(&body, XMQuaternionRotationRollPitchYaw(0, heading, 0));
        for (const f32 pitch : {-0.7f, -0.3f, 0.0f, 0.3f, 0.7f}) {
            const HeroPose pose = PoseFor(Aiming(pitch));
            const XMFLOAT3 hips{3, 1 + pose.hipHeight, -2};
            const auto parts = HeroRig::Place(hips, body, pose);
            const ObjectTransform held = HeroRig::PlaceLauncher(hips, body, pose);
            INFO("pitch " << pitch << ", heading " << heading);
            CHECK(Distance(PointOn(parts[5], {12, 4, 12}), PointOn(held, launcher::kTrigger)) < 0.02f);
            CHECK(Distance(PointOn(parts[4], {12, 4, 12}), PointOn(held, launcher::kFrontGrip)) < 0.06f);
            for (size_t side = 0; side < 2; ++side) { // the arms stay in one piece
                CHECK(Distance(PointOn(parts[2 + side], {12, 2, 12}), PointOn(parts[4 + side], {12, 18, 12})) < 0.002f);
            }
            const XMFLOAT3 tail = PointOn(held, launcher::kTail), muzzle = PointOn(held, launcher::kMuzzle);
            const f32 length = Distance(tail, muzzle);
            CHECK(length == Approx(41 * 0.025f).margin(0.001));
            CHECK((muzzle.y - tail.y) / length == Approx(std::sin(pitch)).margin(0.01));
            CHECK((muzzle.x - tail.x) / length == Approx(std::cos(pitch) * std::sin(heading)).margin(0.01));
            CHECK((muzzle.z - tail.z) / length == Approx(std::cos(pitch) * std::cos(heading)).margin(0.01));
        }
    }
}

TEST_CASE("The launcher kicks back when it fires and hangs on the back beside the hammer in the hand", "[runtime][rocket]") {
    const XMFLOAT4 straight{0, 0, 0, 1};
    const HeroPose rest = PoseFor(Aiming(0.0f)), kick = PoseFor(Aiming(0.0f, 0.05f));
    const XMFLOAT3 hips{0, rest.hipHeight, 0};
    const XMFLOAT3 a = PointOn(HeroRig::PlaceLauncher(hips, straight, rest), launcher::kMuzzle);
    const XMFLOAT3 b = PointOn(HeroRig::PlaceLauncher(hips, straight, kick), launcher::kMuzzle);
    CHECK(b.z < a.z - 0.06f);
    CHECK(b.y > a.y + 0.05f);

    HeroAction hammer;
    const HeroPose pose = PoseFor(hammer);
    const ObjectTransform onBack = HeroRig::PlaceLauncher(hips, straight, pose);
    CHECK(PointOn(onBack, {12, 14, 20}).z < -0.15f);
    CHECK(PointOn(onBack, launcher::kMuzzle).y > PointOn(onBack, launcher::kTail).y + 0.7f);
    // With the launcher in the hands the hammer is at the left hip.
    const XMFLOAT3 belt = PointOn(HeroRig::Place(hips, straight, rest)[10], {12, 10, 12});
    CHECK(belt.x < -0.15f);
    CHECK(std::abs(belt.y - hips.y) < 0.2f);
}

TEST_CASE("A rocket flies straight, faster and faster, until it hits something", "[runtime][rocket]") {
    FireEffects effects = Effects();
    RocketFlight flight;
    REQUIRE(flight.Launch({0, 100, 0}, {0, 0, 1}));
    const RocketFlight::FirstHit wall = [](const auto& from, const auto& direction, f64 reach) -> std::optional<voxel::RayHit> {
        const f64 distance = (1000.0 - from[2]) / direction[2]; // a wall at z = 1000 (25 m)
        if (distance > reach) {
            return {};
        }
        return voxel::RayHit{.voxel = {0, 100, 1000}, .normal = {0, 0, -1}, .distance = distance, .value = {}, .point = {from[0], from[1], 1000.0}};
    };
    std::vector<RocketFlight::Blast> blasts;
    f64 seconds = 0.0;
    while (blasts.empty() && seconds < 3.0) {
        blasts = flight.Update(1.0 / 60.0, wall, kDry, effects);
        effects.Update(1.0 / 60.0);
        seconds += 1.0 / 60.0;
    }
    REQUIRE(blasts.size() == 1);
    CHECK(blasts[0].point == voxel::VoxelSpacePoint{0, 100, 1000});
    CHECK(blasts[0].out[2] == -1.0);
    CHECK_FALSE(blasts[0].water);
    CHECK(flight.Rockets().empty());
    CHECK(seconds < 1.0);
    CHECK(effects.ParticleCount() > 30); // its trail
}

TEST_CASE("A rocket bursts on the water and gives up when it hits nothing", "[runtime][rocket]") {
    FireEffects effects = Effects();
    RocketFlight flight;
    const f64 s = std::sqrt(0.5);
    flight.Launch({0, 60, 0}, {0, -s, s});
    std::vector<RocketFlight::Blast> blasts;
    const RocketFlight::WaterSurface river = [](f64, f64, f64) { return std::optional(0.0f); };
    for (int i = 0; i < 120 && blasts.empty(); ++i) {
        blasts = flight.Update(1.0 / 60.0, kNothing, river, effects);
    }
    REQUIRE(blasts.size() == 1);
    CHECK(blasts[0].water);
    CHECK(blasts[0].point[1] == Approx(0.0).margin(1e-6));
    CHECK(blasts[0].point[2] == Approx(60.0));

    flight.Launch({0, 60, 0}, {0, 1, 0});
    blasts.clear();
    int frames = 0;
    for (; frames < 600 && blasts.empty(); ++frames) {
        blasts = flight.Update(1.0 / 60.0, kNothing, river, effects);
    }
    CHECK(blasts.size() == 1);
    CHECK(static_cast<f64>(frames) / 60.0 == Approx(RocketFlight::kMaxSeconds).margin(0.05));

    for (size_t i = 0; i < RocketFlight::kMaxRockets; ++i) {
        CHECK(flight.Launch({0, 0, 0}, {0, 1, 0}));
    }
    CHECK_FALSE(flight.Launch({0, 0, 0}, {0, 1, 0}));
}

TEST_CASE("Explosions flash, burn out and never grow without bound", "[runtime][rocket]") {
    FireEffects effects = Effects();
    effects.Explosion({0, 1, 0}, {0, 1, 0}, 1.5f, false);
    CHECK(effects.ParticleCount() > 200);
    std::vector<FlashLight> lights;
    effects.GatherLights(lights);
    REQUIRE(lights.size() == 1);
    CHECK(lights[0].color.x > 50.0f);
    std::vector<RubbleInstance> boxes;
    effects.Update(1.0 / 60.0);
    effects.Gather({20, 1, 0}, boxes);
    CHECK(boxes.size() > 200);
    for (const RubbleInstance& b : boxes) {
        CHECK(b.material >= 10);
        CHECK(b.material <= 17);
        CHECK(b.size[0] >= 1);
    }
    for (int i = 0; i < 60 * 4; ++i) {
        effects.Update(1.0 / 60.0);
    }
    CHECK(effects.ParticleCount() == 0);
    lights.clear();
    effects.GatherLights(lights);
    CHECK(lights.empty());
    for (int i = 0; i < 40; ++i) {
        effects.Explosion({0, 1, 0}, {0, 1, 0}, 1.5f, i % 2 == 0);
    }
    CHECK(effects.ParticleCount() <= FireEffects::kMaxParticles);
}

TEST_CASE("A scene lays down a launcher, a script takes it in hand", "[runtime][rocket][scene]") {
    const auto scene = Scene::Parse("NOVA-SCENE 1\nhero h.rhai 2 3 180\nlauncher l.rhai 1.5 -2 45\n", "Scenes");
    REQUIRE(scene);
    REQUIRE(scene->launcher);
    CHECK(scene->launcher->z == -2.0f);
    CHECK(scene->launcher->heading == 45.0f);
    CHECK_FALSE(Scene::Parse("NOVA-SCENE 1\nlauncher l.rhai 1 2 3\n", "Scenes")); // nobody to carry it
    auto script = PlayScript::Parse("2, 1 0.2");
    REQUIRE(script);
    CHECK(script->Next(0.1).input.weapon == 2);
    CHECK(script->Next(0.1).input.weapon == 1);
    CHECK(script->Next(0.1).input.weapon == 0);
}
