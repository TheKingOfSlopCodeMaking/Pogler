#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <memory>

#include "Physics/CarDynamics.h"
#include "Physics/PhysicsWorld.h"

using namespace nova;
using namespace nova::physics;
using namespace DirectX;
using Catch::Approx;

namespace {

// A car of simple boxes with the size, weight and balance of the real one, on a level road at y = 0.
struct Car {
    std::unique_ptr<PhysicsWorld> world = std::move(*PhysicsWorld::Create({.threadCount = 1}));
    BodyId body = kInvalidBody;
    std::unique_ptr<CarDynamics> dynamics;
    f32 grip = 1.2f;

    explicit Car(f32 heavier = 1.0f) {
        const BoxDesc boxes[] = {{{1.0f, 0.3f, 2.2f}, {0.9f, 0.15f, 2.1f}, 400.0f * heavier},   // floor, front and tail
                                 {{1.0f, 0.55f, 1.2f}, {0.4f, 0.2f, 0.5f}, 2000.0f * heavier}}; // engine
        body = world->CreateDynamic(boxes, {});
        world->SetDamping(body, 0.0f, 0.0f);
        CarSpec spec;
        for (size_t i = 0; i < 4; ++i) {
            spec.wheels[i].hub = {i % 2 == 0 ? 0.2f : 1.8f, 0.34f, i < 2 ? 3.45f : 0.825f};
            spec.wheels[i].front = i < 2;
        }
        dynamics = std::make_unique<CarDynamics>(spec, world->GetMassProperties(body));
    }
    [[nodiscard]] BodyState State() const { return world->GetState(body); }
    [[nodiscard]] f32 Speed() const { return std::hypot(State().linearVelocity.x, State().linearVelocity.z); }
    void Step(const CarControls& controls) {
        const BodyState s = State();
        std::vector<AppliedImpulse> impulses;
        dynamics->Step({s.position, s.rotation, s.centerOfMass, s.linearVelocity, s.angularVelocity}, world->GetMassProperties(body), controls,
                       1.0f / 60.0f,
                       [this](const XMFLOAT3& from, const XMFLOAT3& down, f32 reach) -> std::optional<GroundContact> {
                           const f32 t = -from.y / down.y;
                           return down.y < -0.1f && t < reach ? std::optional(GroundContact{t, grip}) : std::nullopt;
                       },
                       impulses);
        for (const AppliedImpulse& i : impulses) {
            world->AddImpulse(body, i.impulse, i.point);
        }
        world->Step();
    }
    void Run(f32 seconds, const CarControls& controls) {
        for (int i = 0; i < static_cast<int>(seconds * 60.0f); ++i) {
            Step(controls);
        }
    }
    // Seconds until it is this fast (km/h) at full throttle.
    f32 Reach(f32 kmh) {
        for (int i = 0; i < 60 * 60; ++i) {
            if (Speed() * 3.6f >= kmh) {
                return static_cast<f32>(i) / 60.0f;
            }
            Step({.drive = 1.0f});
        }
        return 1e9f;
    }
};

} // namespace

TEST_CASE("A car stands on its springs and carries its weight on four wheels", "[physics][car]") {
    Car car;
    const f32 mass = car.world->GetMass(car.body);
    CHECK(mass == Approx(1550.0f).epsilon(0.05));
    car.Run(3.0f, {});
    CHECK(std::abs(car.State().position.y) < 0.01f);
    CHECK(car.Speed() < 0.02f);
    f32 load = 0.0f;
    for (const auto& w : car.dynamics->Wheels()) {
        load += w.load;
    }
    CHECK(load == Approx(mass * 9.81f).epsilon(0.02));
}

TEST_CASE("The Lamborghini is as quick as the published figures say", "[physics][car]") {
    // Huracan LP 610-4: 0-100 km/h in 3.2 s, 0-200 in 9.9 s, 325 km/h; from 100 km/h it stops in about 32 m.
    Car car;
    car.Run(1.0f, {});
    CHECK(car.Reach(100.0f) == Approx(3.2f).margin(0.5));
    Car second;
    second.Run(1.0f, {});
    CHECK(second.Reach(200.0f) == Approx(9.9f).margin(1.5));
    second.Run(60.0f, {.drive = 1.0f});
    CHECK(second.Speed() * 3.6f == Approx(325.0f).margin(15.0));

    Car third;
    third.Run(1.0f, {});
    third.Reach(100.0f);
    const f32 z = third.State().position.z;
    for (int i = 0; i < 600 && third.State().linearVelocity.z > 0.3f; ++i) {
        third.Step({.drive = -1.0f});
    }
    CHECK(third.State().position.z - z == Approx(33.0f).margin(3.0));
}

TEST_CASE("On ice the same car takes far longer to stop, and a heavier one accelerates less", "[physics][car]") {
    Car car;
    car.Run(1.0f, {});
    car.Reach(60.0f);
    car.grip = 0.12f;
    const f32 z = car.State().position.z;
    for (int i = 0; i < 3000 && car.State().linearVelocity.z > 0.3f; ++i) {
        car.Step({.drive = -1.0f});
    }
    CHECK(car.State().position.z - z > 90.0f);

    Car heavy(2.0f);
    heavy.Run(1.0f, {});
    Car light;
    light.Run(1.0f, {});
    CHECK(heavy.Reach(200.0f) > 1.7f * light.Reach(200.0f));
}

TEST_CASE("It steers, stays on its wheels, and goes backwards", "[physics][car]") {
    Car car;
    car.Run(1.0f, {});
    car.Reach(70.0f);
    car.Run(2.0f, {.steer = 1.0f});
    CHECK(car.State().linearVelocity.x > 2.0f); // to the right
    XMFLOAT3 up;
    const XMFLOAT4 q = car.State().rotation;
    XMStoreFloat3(&up, XMVector3Rotate(XMVectorSet(0, 1, 0, 0), XMLoadFloat4(&q)));
    CHECK(up.y > 0.98f);

    Car back;
    back.Run(1.0f, {});
    back.Run(2.0f, {.drive = -1.0f});
    CHECK(back.State().linearVelocity.z < -3.0f);
    CHECK(back.dynamics->Gear() == -1);
    back.Run(4.0f, {.handbrake = true});
    CHECK(back.Speed() < 0.1f);
}
