#include <catch2/catch_approx.hpp>

#include <cmath>
#include <catch2/catch_test_macros.hpp>

#include <array>

#include "Physics/PhysicsWorld.h"

using Catch::Approx;
using namespace nova::physics;

namespace {

std::unique_ptr<PhysicsWorld> MakeWorld() {
    auto world = PhysicsWorld::Create({.maxBodies = 1024, .threadCount = 2, .fixedTimestep = 1.0f / 60.0f});
    REQUIRE(world.has_value());
    return std::move(*world);
}

// A 10 m x 1 m x 10 m slab whose top face is at y = 0.
BodyId AddGround(PhysicsWorld& world) {
    const std::array<BoxDesc, 1> ground = {BoxDesc{{0.0f, -0.5f, 0.0f}, {5.0f, 0.5f, 5.0f}, 2000.0f}};
    return world.CreateStatic(ground, {0.0f, 0.0f, 0.0f});
}

} // namespace

TEST_CASE("A dropped box falls under gravity and comes to rest on the ground", "[physics]") {
    auto world = MakeWorld();
    REQUIRE(AddGround(*world) != kInvalidBody);

    const std::array<BoxDesc, 1> box = {BoxDesc{{0.0f, 0.0f, 0.0f}, {0.25f, 0.25f, 0.25f}, 1000.0f}};
    const BodyId body = world->CreateDynamic(box, {.position = {0.0f, 3.0f, 0.0f}});
    REQUIRE(body != kInvalidBody);
    CHECK(world->GetMass(body) == Approx(125.0f).epsilon(0.01)); // 0.5^3 m^3 * 1000 kg/m^3

    // After 0.5 s of free fall it has dropped ~1.2 m (g t^2 / 2) and is still moving.
    for (int i = 0; i < 30; ++i) {
        world->Step();
    }
    const BodyState falling = world->GetState(body);
    CHECK(falling.position.y == Approx(3.0f - 0.5f * 9.81f * 0.25f).margin(0.05));
    CHECK(falling.linearVelocity.y < -4.0f);

    for (int i = 0; i < 600; ++i) {
        world->Step();
    }
    const BodyState resting = world->GetState(body);
    CHECK(resting.position.y == Approx(0.25f).margin(0.005)); // sits on the ground (within 5 mm)
    CHECK_FALSE(resting.active);                             // went to sleep
}

TEST_CASE("Compound bodies get their mass from per-box densities", "[physics]") {
    auto world = MakeWorld();
    // Two 1 m^3 boxes: wood-like and metal-like.
    const std::array<BoxDesc, 2> boxes = {BoxDesc{{0.0f, 0.0f, 0.0f}, {0.5f, 0.5f, 0.5f}, 700.0f},
                                          BoxDesc{{1.0f, 0.0f, 0.0f}, {0.5f, 0.5f, 0.5f}, 7800.0f}};
    const BodyId body = world->CreateDynamic(boxes, {.position = {0.0f, 10.0f, 0.0f}});
    REQUIRE(body != kInvalidBody);
    CHECK(world->GetMass(body) == Approx(8500.0f).epsilon(0.01));
    CHECK(world->BodyCount() == 1);
    world->RemoveBody(body);
    CHECK(world->BodyCount() == 0);
}

TEST_CASE("Impulses push bodies and wake them", "[physics]") {
    auto world = MakeWorld();
    AddGround(*world);
    const std::array<BoxDesc, 1> box = {BoxDesc{{0.0f, 0.0f, 0.0f}, {0.25f, 0.25f, 0.25f}, 1000.0f}};
    const BodyId body = world->CreateDynamic(box, {.position = {0.0f, 0.25f, 0.0f}});
    for (int i = 0; i < 300; ++i) {
        world->Step();
    }
    REQUIRE_FALSE(world->GetState(body).active);

    world->AddImpulse(body, {500.0f, 0.0f, 0.0f}, {0.0f, 0.25f, 0.0f});
    CHECK(world->GetState(body).active);
    world->Step();
    CHECK(world->GetState(body).linearVelocity.x > 1.0f);
}

TEST_CASE("Several physics worlds can exist one after another", "[physics]") {
    for (int i = 0; i < 3; ++i) {
        auto world = MakeWorld();
        AddGround(*world);
        world->Step();
        CHECK(world->BodyCount() == 1);
    }
}

TEST_CASE("Hard landings are reported with their impulse and place, resting contact is not", "[physics]") {
    auto created = PhysicsWorld::Create({.threadCount = 1});
    REQUIRE(created.has_value());
    PhysicsWorld& world = **created;
    const BoxDesc ground{{0, -0.5f, 0}, {5, 0.5f, 5}};
    const BodyId floor = world.CreateStatic(std::span(&ground, 1), {0, 0, 0});
    const BoxDesc box{{0, 0, 0}, {0.1f, 0.1f, 0.1f}, 2000.0f}; // 16 kg
    const BodyId body = world.CreateDynamic(std::span(&box, 1), {.position = {1.0f, 1.35f, 2.0f}, .continuousCollision = false});
    const float mass = world.GetMass(body);
    std::vector<ContactImpact> hits;
    int lastHitStep = 0;
    for (int step = 0; step < 240; ++step) {
        world.Step();
        for (const ContactImpact& hit : world.Impacts()) {
            hits.push_back(hit);
            lastHitStep = step;
        }
    }
    REQUIRE(!hits.empty());
    CHECK(hits[0].a == body);
    CHECK(hits[0].b == floor);
    CHECK(hits[0].bIsStatic);
    CHECK(std::abs(hits[0].point.x - 1.0f) < 0.15f);
    CHECK(std::abs(hits[0].point.y) < 0.1f);
    // It fell 1.25 m, so it arrives at 4.95 m/s.
    CHECK(hits[0].impulse > mass * 3.0f);
    CHECK(hits[0].impulse < mass * 6.0f);
    CHECK(lastHitStep < 120);
}

TEST_CASE("Small fast bodies do not pass through thin walls", "[physics]") {
    auto created = PhysicsWorld::Create({.threadCount = 1});
    REQUIRE(created.has_value());
    PhysicsWorld& world = **created;
    const BoxDesc wall{{0, 0, 0}, {0.0125f, 2.0f, 2.0f}}; // one voxel thick
    world.CreateStatic(std::span(&wall, 1), {0, 0, 0});
    const BoxDesc box{{0, 0, 0}, {0.05f, 0.05f, 0.05f}, 2000.0f};
    std::vector<BodyId> bodies;
    for (int i = 0; i < 8; ++i) {
        bodies.push_back(world.CreateDynamic(
            std::span(&box, 1), {.position = {-1.0f - 0.03f * static_cast<float>(i), 1.0f, -1.6f + 0.4f * static_cast<float>(i)},
                                 .linearVelocity = {8.0f + 4.0f * static_cast<float>(i), 1.0f, 0.0f}})); // up to 36 m/s
    }
    for (int step = 0; step < 20; ++step) {
        world.Step();
    }
    for (const BodyId body : bodies) {
        CHECK(world.GetState(body).valid);
        CHECK(world.GetState(body).position.x < 0.0f);
    }
}

TEST_CASE("A held body stays where it is and then goes on as before", "[physics]") {
    auto world = PhysicsWorld::Create({});
    REQUIRE(world.has_value());
    const BoxDesc box{{0.1f, 0.1f, 0.1f}, {0.1f, 0.1f, 0.1f}, 1000.0f};
    DynamicBodyDesc desc;
    desc.position = {0.0f, 10.0f, 0.0f};
    desc.linearVelocity = {3.0f, 0.0f, 0.0f};
    const BodyId id = (*world)->CreateDynamic({&box, 1}, desc);
    const BodyId other = (*world)->CreateDynamic({&box, 1}, {.position = {5.0f, 10.0f, 0.0f}});
    (*world)->SetHeld(id, true);
    (*world)->SetHeld(id, true);
    for (int i = 0; i < 30; ++i) {
        (*world)->Step();
        (*world)->PutToSleep(id);                                                       // neither of these
        (*world)->ActivateBodiesInBox({-1.0f, 9.0f, -1.0f}, {1.0f, 11.0f, 1.0f}); // is an error
    }
    auto state = (*world)->GetState(id);
    CHECK(std::abs(state.position.x) < 1e-4f);
    CHECK(std::abs(state.position.y - 10.0f) < 1e-4f);
    CHECK(state.linearVelocity.x == 3.0f);
    CHECK(state.active);
    CHECK((*world)->GetState(other).position.y < 9.0f); // the others fall meanwhile

    (*world)->AddImpulse(id, {8.0f, 0.0f, 0.0f}, state.centerOfMass); // 8 kg: 1 m/s more
    (*world)->SetHeld(id, false);
    (*world)->Step();
    state = (*world)->GetState(id);
    CHECK(state.linearVelocity.x > 3.9f);
    CHECK(state.linearVelocity.y < -0.1f);
    CHECK(state.position.x > 0.05f);
    (*world)->SetHeld(id, true);
    (*world)->RemoveBody(id);
    (*world)->Step();
    CHECK((*world)->BodyCount() == 1);
}

TEST_CASE("Bodies of a group pass through each other until one leaves it", "[physics]") {
    auto physics = MakeWorld();
    const BoxDesc box{{0, 0, 0}, {0.5f, 0.5f, 0.5f}, 1000.0f};
    const BodyId floor = physics->CreateDynamic({&box, 1}, {.position = {0, 2.0f, 0}, .group = 7});
    physics->SetHeld(floor, true);
    const BodyId through = physics->CreateDynamic({&box, 1}, {.position = {0, 4.0f, 0}, .group = 7});
    for (int i = 0; i < 40; ++i) {
        physics->Step();
    }
    CHECK(physics->GetState(through).position.y < 2.0f);
    const BodyId stopped = physics->CreateDynamic({&box, 1}, {.position = {0, 4.0f, 0}, .group = 7});
    physics->LeaveGroup(stopped);
    for (int i = 0; i < 90; ++i) {
        physics->Step();
    }
    CHECK(physics->GetState(stopped).position.y > 2.9f);
}

TEST_CASE("A calm body slows down by itself and can be set free again", "[physics]") {
    auto physics = MakeWorld();
    const BoxDesc box{{0, 0, 0}, {0.25f, 0.25f, 0.25f}, 1000.0f};
    const BodyId calm = physics->CreateDynamic({&box, 1}, {.position = {0, 50.0f, 0}});
    const BodyId free = physics->CreateDynamic({&box, 1}, {.position = {5.0f, 50.0f, 0}});
    physics->SetCalm(calm, true);
    for (int i = 0; i < 60; ++i) {
        physics->Step();
    }
    CHECK(physics->GetState(calm).linearVelocity.y > -4.0f);
    CHECK(physics->GetState(free).linearVelocity.y < -9.0f);
    physics->SetCalm(calm, false);
    for (int i = 0; i < 30; ++i) {
        physics->Step();
    }
    CHECK(physics->GetState(calm).linearVelocity.y < -6.0f);
}
