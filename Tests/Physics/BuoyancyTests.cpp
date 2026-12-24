// Buoyancy and water drag on real PhysX bodies, with a flat water surface at y = 1 m.

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <vector>

#include "Physics/PhysicsWorld.h"
#include "Water/Buoyancy.h"

using namespace nova;
using namespace nova::physics;
using namespace DirectX;

namespace {

constexpr f32 kSurface = 1.0f;
constexpr f32 kHalf = 0.1f; // 20 cm cubes

std::unique_ptr<PhysicsWorld> MakeWorld() {
    auto world = PhysicsWorld::Create({.maxBodies = 64, .threadCount = 1, .fixedTimestep = 1.0f / 60.0f});
    REQUIRE(world.has_value());
    const std::array<BoxDesc, 1> ground = {BoxDesc{{0.0f, -0.5f, 0.0f}, {5.0f, 0.5f, 5.0f}, 2000.0f}};
    REQUIRE((*world)->CreateStatic(ground, {0.0f, 0.0f, 0.0f}) != kInvalidBody);
    return std::move(*world);
}

// 6x6x6 sample points filling the cube (body origin at the cube's min corner).
std::vector<XMFLOAT3> CubeSamples() {
    std::vector<XMFLOAT3> samples;
    for (int y = 0; y < 6; ++y)
        for (int z = 0; z < 6; ++z)
            for (int x = 0; x < 6; ++x)
                samples.push_back({(x + 0.5f) / 6.0f * 2 * kHalf, (y + 0.5f) / 6.0f * 2 * kHalf, (z + 0.5f) / 6.0f * 2 * kHalf});
    return samples;
}

// Simulates a cube of the given density released at y0 (bottom face) for `seconds`.
BodyState Simulate(f32 density, f32 y0, f32 seconds) {
    auto world = MakeWorld();
    const std::array<BoxDesc, 1> box = {BoxDesc{{kHalf, kHalf, kHalf}, {kHalf, kHalf, kHalf}, density}};
    const BodyId body = world->CreateDynamic(box, {.position = {0.0f, y0, 0.0f}});
    REQUIRE(body != kInvalidBody);

    const auto samples = CubeSamples();
    const f32 volumePerSample = (2 * kHalf) * (2 * kHalf) * (2 * kHalf) / static_cast<f32>(samples.size());
    // Flat water with a 2.5 cm transition band at the surface, like one voxel.
    const water::SubmergedFunction submerged = [](const XMFLOAT3& p) {
        return std::clamp((kSurface - p.y) / 0.025f + 0.5f, 0.0f, 1.0f);
    };
    std::vector<water::PointImpulse> impulses;
    const int steps = static_cast<int>(seconds * 60.0f);
    for (int i = 0; i < steps; ++i) {
        const BodyState s = world->GetState(body);
        impulses.clear();
        water::ComputeBuoyancy(samples, volumePerSample,
                               {s.position, s.rotation, s.centerOfMass, s.linearVelocity, s.angularVelocity},
                               world->FixedTimestep(), submerged, impulses);
        for (const auto& impulse : impulses) {
            world->AddImpulse(body, impulse.impulse, impulse.point);
        }
        world->Step();
    }
    return world->GetState(body);
}

} // namespace

TEST_CASE("Wood floats with 70 % of its volume under water", "[physics][water]") {
    // Released fully submerged; wood (700 kg/m^3) rises and floats.
    const BodyState s = Simulate(700.0f, 0.3f, 10.0f);
    const f32 depthUnder = kSurface - (s.centerOfMass.y - kHalf); // how deep the bottom face sits
    INFO("bottom face " << depthUnder << " m under the surface (expected 0.14 m = 70 % of 0.2 m)");
    CHECK(depthUnder > 0.11f);
    CHECK(depthUnder < 0.17f);
    CHECK(std::abs(s.linearVelocity.y) < 0.05f);
}

TEST_CASE("Stone sinks to the bottom and the water slows it down", "[physics][water]") {
    // Dropped from 0.5 m above the water. In free fall its center would be at 0.37 m after 0.5 s,
    // moving at 4.9 m/s; lift and drag keep it higher and slower. After 5 s it rests on the floor.
    const BodyState early = Simulate(2600.0f, 1.5f, 0.5f);
    INFO("after 0.5 s: center at " << early.centerOfMass.y << " m, " << early.linearVelocity.y << " m/s");
    CHECK(early.centerOfMass.y > 0.42f);
    CHECK(early.linearVelocity.y > -4.5f);
    CHECK(early.linearVelocity.y < -1.0f); // still sinking
    const BodyState late = Simulate(2600.0f, 1.5f, 5.0f);
    CHECK(late.centerOfMass.y < kHalf + 0.02f);
}

TEST_CASE("Nothing happens above the water", "[physics][water]") {
    std::vector<water::PointImpulse> impulses;
    const auto samples = CubeSamples();
    const f32 fraction = water::ComputeBuoyancy(samples, 1e-4f, {{0.0f, 2.0f, 0.0f}}, 1.0f / 60.0f,
                                                [](const XMFLOAT3& p) { return p.y < kSurface ? 1.0f : 0.0f; }, impulses);
    CHECK(fraction == 0.0f);
    CHECK(impulses.empty());
}
