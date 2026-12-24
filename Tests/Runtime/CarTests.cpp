#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <filesystem>

#include "Core/Time.h"
#include "Interop/ModelFile.h"
#include "Physics/PhysicsWorld.h"
#include "Runtime/Car.h"
#include "Voxel/Fracture.h"
#include "Voxel/Model.h"
#include "Voxel/VoxelConstants.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace DirectX;

namespace {

constexpr f32 kV = voxel::kDefaultVoxelSize;

// The car of the game on a road of asphalt whose surface is at y = 0, heading to +z.
struct Road {
    voxel::MaterialRegistry materials = voxel::MaterialRegistry::CreateDefault();
    std::shared_ptr<const CarKit> kit;
    voxel::VoxelWorld world;
    std::unique_ptr<physics::PhysicsWorld> physics;
    physics::BodyId body = physics::kInvalidBody;
    std::unique_ptr<Car> car;
    f64 slowestMs = 0.0, totalMs = 0.0;
    u32 steps = 0;
    u64 broken = 0;

    explicit Road(i32 length) {
        const auto model = interop::LoadModel(std::filesystem::path(NOVA_PROJECT_DIR) / "Models" / "lamborghini.rhai");
        REQUIRE(model);
        const auto ids = voxel::RegisterModelPalette(materials, *model);
        REQUIRE(ids);
        kit = MakeCarKit(voxel::CutFromModel(*model, *ids, {0, 0, 0},
                                             {static_cast<i32>(model->size[0]), static_cast<i32>(model->size[1]), static_cast<i32>(model->size[2])}),
                         materials);
        std::vector<voxel::MaterialBox> road;
        for (i32 z = -40; z < length; z += 200) {
            road.push_back({{-90, -8, z}, {255, 8, 200}, voxel::materials::Concrete});
            road.push_back({{165, -8, z}, {40, 8, 200}, voxel::materials::Concrete});
        }
        std::vector<std::pair<voxel::ChunkCoord, u64>> touched;
        world.FillBoxes(road, touched);
        auto made = physics::PhysicsWorld::Create({});
        REQUIRE(made);
        physics = std::move(*made);
        physics::DynamicBodyDesc desc;
        desc.position = {0, 0.01f, 0};
        body = physics->CreateDynamic(kit->body.shape, desc);
        physics->SetDamping(body, 0.0f, 0.05f);
        physics->SetMass(body, kit->mass);
        physics->SetGhost(body, true);
        car = std::make_unique<Car>(kit, materials, physics->GetMassProperties(body));
        car->driven = true;
    }
    void Run(f32 seconds) {
        const f32 dt = physics->FixedTimestep();
        for (f32 t = 0.0f; t < seconds; t += dt) {
            Stopwatch clock;
            const auto motion = car->Step(world, physics->GetState(body), physics->GetMassProperties(body), false, dt);
            const f64 ms = clock.Elapsed() * 1000.0;
            slowestMs = std::max(slowestMs, ms);
            totalMs += ms;
            ++steps;
            if (motion.crashed) {
                physics->SetVelocity(body, {motion.during.x, motion.during.y + 9.81f * dt, motion.during.z}, motion.spin);
            } else {
                for (const auto& i : motion.impulses) {
                    physics->AddImpulse(body, i.impulse, i.point);
                }
            }
            physics->BeginStep();
            REQUIRE(physics->FinishStep(1000.0));
            if (motion.crashed) {
                physics->SetVelocity(body, motion.after, motion.spin);
            }
            for (const Car::Damage& d : car->TakeDamage()) {
                broken += d.voxels.size();
                for (const auto& v : d.voxels) {
                    world.SetVoxel(v, voxel::kAir);
                }
            }
        }
    }
};

} // namespace

TEST_CASE("The body of the car hangs together without its wheels", "[car][vehicle]") {
    Road road(100);
    const auto parts = voxel::SplitIntoFragments(*road.kit->body.grid, 1, 0);
    for (const auto& p : parts) {
        INFO("part of " << p.voxelCount << " voxels at " << p.min.x << ' ' << p.min.y << ' ' << p.min.z << " size " << p.size[0] << 'x' << p.size[1] << 'x' << p.size[2]);
        CHECK(p.voxelCount > 50'000);
    }
    CHECK(parts.size() == 1);
    for (const CarKit::Wheel& w : road.kit->wheels) {
        CHECK(w.grid.voxelCount > 3000);
        CHECK(w.mount > 400);
    }
    CHECK(std::abs(road.physics->GetMassProperties(road.body).mass - 1422.0f) < 60.0f);
}

TEST_CASE("Driving fast on a smooth road does no harm to the car", "[car][vehicle]") {
    Road road(20'000);
    road.Run(1.0f);
    road.car->controls.drive = 1.0f;
    road.Run(9.0f);
    const auto state = road.physics->GetState(road.body);
    INFO("speed " << state.linearVelocity.z * 3.6f << " km/h, height " << state.position.y << ", x " << state.position.x << ", step " << road.totalMs / road.steps << " ms, slowest " << road.slowestMs);
    CHECK(state.linearVelocity.z > 45.0f);
    CHECK_FALSE(road.car->LastCrash());
    CHECK(road.broken == 0);
#ifdef NDEBUG // says nothing about a build without optimization
    CHECK(road.totalMs / road.steps < 1.0);
#endif
    road.car->controls.drive = -1.0f;
    road.Run(2.0f);
    CHECK_FALSE(road.car->LastCrash());
}
