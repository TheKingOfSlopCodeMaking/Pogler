#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

#include "Physics/PhysicsWorld.h"
#include "Voxel/Materials.h"
#include "Water/BoatHull.h"

using namespace nova;
using namespace DirectX;
using Catch::Approx;

namespace {

// An open box, 1.6 x 0.8 x 4 m with 10 cm thick sides: 3 m^2 of plank under 6.4 m^2 of water.
struct Boat {
    voxel::DetachedCluster grid;
    water::BoatHull hull;
    std::unique_ptr<physics::PhysicsWorld> world;
    physics::BodyId body = physics::kInvalidBody;
    f32 mass = 0;
    f32 wet = 0;

    Boat() {
        grid.size = {64, 32, 160};
        grid.materials.assign(64 * 32 * 160, voxel::kAirMaterial);
        for (i32 y = 0; y < 32; ++y) {
            for (i32 z = 0; z < 160; ++z) {
                for (i32 x = 0; x < 64; ++x) {
                    if (y < 4 || x < 4 || x >= 60 || z < 4 || z >= 156) {
                        grid.materials[grid.Index(x, y, z)] = voxel::materials::Wood;
                    }
                }
            }
        }
        hull = water::MakeBoatHull(grid, 0, 32);
        world = std::move(*physics::PhysicsWorld::Create({.threadCount = 1}));
        const physics::BoxDesc boxes[] = {{{0.8f, 0.05f, 2.0f}, {0.8f, 0.05f, 2.0f}, 700.0f},
                                          {{0.05f, 0.45f, 2.0f}, {0.05f, 0.35f, 2.0f}, 700.0f},
                                          {{1.55f, 0.45f, 2.0f}, {0.05f, 0.35f, 2.0f}, 700.0f},
                                          {{0.8f, 0.45f, 0.05f}, {0.7f, 0.35f, 0.05f}, 700.0f},
                                          {{0.8f, 0.45f, 3.95f}, {0.7f, 0.35f, 0.05f}, 700.0f}};
        body = world->CreateDynamic(boxes, {.position = {0, -0.1f, 0}});
        mass = world->GetMass(body);
    }
    void Run(f32 seconds, water::BoatControls controls) {
        for (int i = 0; i < static_cast<int>(seconds * 60.0f); ++i) {
            const auto s = world->GetState(body);
            std::vector<water::PointImpulse> impulses;
            wet = water::ComputeBoatForces(hull, {s.position, s.rotation, s.centerOfMass, s.linearVelocity, s.angularVelocity}, mass,
                                           controls, 1.0f / 60.0f, [](const XMFLOAT3&) { return std::optional(0.0f); }, impulses);
            for (const auto& p : impulses) {
                world->AddImpulse(body, p.impulse, p.point);
            }
            world->Step();
        }
    }
    [[nodiscard]] XMFLOAT3 Direction(XMFLOAT3 axis) const {
        const auto s = world->GetState(body);
        XMFLOAT3 out;
        XMStoreFloat3(&out, XMVector3Rotate(XMLoadFloat3(&axis), XMLoadFloat4(&s.rotation)));
        return out;
    }
};

} // namespace

TEST_CASE("A boat floats by the space inside its hull and stays upright", "[water][boat]") {
    Boat boat;
    f32 volume = 0;
    for (const auto& c : boat.hull.columns) {
        volume += c.area * (c.top - c.bottom);
    }
    CHECK(volume == Approx(1.6f * 0.8f * 4.0f).epsilon(0.01));
    boat.Run(6.0f, {});
    const auto s = boat.world->GetState(boat.body);
    CHECK(boat.wet * volume * 1000.0f == Approx(boat.mass).epsilon(0.03)); // displaces its own weight
    CHECK(s.position.y == Approx(-boat.mass / 6400.0f).margin(0.02));
    CHECK(boat.Direction({0, 1, 0}).y > 0.999f);
    CHECK(std::abs(s.linearVelocity.y) < 0.02f);
}

TEST_CASE("The engine drives the boat ahead at a sensible speed, and steering turns it", "[water][boat]") {
    Boat boat;
    boat.Run(12.0f, {1.0f, 0.0f});
    auto s = boat.world->GetState(boat.body);
    CHECK(s.linearVelocity.z > 7.0f);
    CHECK(s.linearVelocity.z < 11.0f);
    CHECK(std::abs(s.position.x) < 0.5f);
    CHECK(boat.Direction({0, 1, 0}).y > 0.97f); // neither rears up nor dives

    boat.Run(1.5f, {1.0f, 1.0f}); // to the right
    CHECK(boat.Direction({0, 0, 1}).x > 0.4f);
    CHECK(boat.Direction({0, 1, 0}).y > 0.965f); // leans by 15 degrees at most
    boat.Run(20.0f, {0.0f, 0.0f}); // engine off: it comes to a stop
    s = boat.world->GetState(boat.body);
    CHECK(std::hypot(s.linearVelocity.x, s.linearVelocity.z) < 0.6f);
    boat.Run(6.0f, {-1.0f, 0.0f});
    const auto ahead = boat.Direction({0, 0, 1});
    s = boat.world->GetState(boat.body);
    CHECK(s.linearVelocity.x * ahead.x + s.linearVelocity.z * ahead.z < -2.0f);
}

TEST_CASE("A boat on dry land has no drive", "[water][boat]") {
    const Boat boat;
    std::vector<water::PointImpulse> impulses;
    CHECK(water::ComputeBoatForces(boat.hull, {}, 500.0f, {1.0f, 1.0f}, 1.0f / 60.0f,
                                   [](const XMFLOAT3&) { return std::optional<f32>(); }, impulses) == 0.0f);
    CHECK(impulses.empty());
}
