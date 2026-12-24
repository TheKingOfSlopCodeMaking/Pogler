#include <catch2/catch_approx.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <map>
#include <string>
#include <memory>

#include "Core/Time.h"
#include "Destruction/Crush.h"
#include "Interop/ModelFile.h"
#include "Voxel/Model.h"
#include "Voxel/VoxelConstants.h"
#include "Voxel/VoxelWorld.h"

using namespace nova;
using namespace nova::destruction;
using namespace DirectX;
using Catch::Approx;

namespace {

constexpr f32 kV = voxel::kDefaultVoxelSize;

struct Crash {
    f32 seconds = 0.0f, depth = 0.0f, peakG = 0.0f, energy = 0.0f, stopSpeed = 0.0f;
    size_t worldVoxels = 0, crumbs = 0;
    f64 massBefore = 0.0, massAfter = 0.0, slowestMs = 0.0;
    XMFLOAT3 velocity{}, spin{};
};

// The Lamborghini as the game has it, its nose one meter from a wall that starts at z = 0.
struct Lab {
    voxel::MaterialRegistry materials = voxel::MaterialRegistry::CreateDefault();
    voxel::VoxelWorld world;
    voxel::DetachedCluster car;

    Lab() {
        const auto model = interop::LoadModel(std::filesystem::path(NOVA_PROJECT_DIR) / "Models" / "lamborghini.rhai");
        REQUIRE(model);
        const auto ids = voxel::RegisterModelPalette(materials, *model);
        REQUIRE(ids);
        car = voxel::CutFromModel(*model, *ids, {0, 0, 0},
                                  {static_cast<i32>(model->size[0]), static_cast<i32>(model->size[1]), static_cast<i32>(model->size[2])});
    }
    void Wall(voxel::MaterialId material, i32 thickness, i32 fromX = -80) {
        for (i32 y = 0; y < 80; ++y) {
            for (i32 z = 0; z < thickness; ++z) {
                for (i32 x = fromX; x < 80; ++x) {
                    world.SetVoxel({x, y, z}, voxel::Voxel{material});
                }
            }
        }
    }
    Crash Run(f32 kmh, f32 heavier = 1.0f, f32 seconds = 0.4f) {
        CrushBody body(voxel::DetachedCluster(car), materials);
        for (f32& m : body.mass) {
            m *= heavier;
        }
        Crash crash;
        crash.massBefore = body.TotalMass();
        CrushMotion motion;
        motion.mass = static_cast<f32>(crash.massBefore);
        motion.position = {-42.0f * kV, 0.2f, -(180.0f * kV) - 0.05f};
        motion.centerOfMass = {0.0f, 0.2f + 0.45f, motion.position.z + 1.9f};
        motion.velocity = {0, 0, kmh / 3.6f};
        motion.inertia = {motion.mass * 1.5f, motion.mass * 1.7f, motion.mass * 0.35f};
        CrushSolver solver(materials);
        const f32 dt = 1.0f / 60.0f;
        for (f32 t = 0.0f; t < seconds; t += dt) {
            Stopwatch clock;
            const auto r = solver.Step(world, body, motion, dt);
            crash.slowestMs = std::max(crash.slowestMs, clock.Elapsed() * 1000.0);
            motion.position = {motion.position.x + r.travelled.x, motion.position.y + r.travelled.y, motion.position.z + r.travelled.z};
            motion.centerOfMass = {motion.centerOfMass.x + r.travelled.x, motion.centerOfMass.y + r.travelled.y, motion.centerOfMass.z + r.travelled.z};
            for (const auto& [v, m] : r.broken.voxels) {
                world.SetVoxel(v, voxel::kAir);
            }
            crash.worldVoxels += r.broken.voxels.size();
            crash.crumbs += r.crumbs.size();
            crash.energy += r.energy;
            crash.peakG = std::max(crash.peakG, r.deceleration / 9.81f);
            crash.seconds += r.touched && motion.velocity.z > 0.3f ? dt : 0.0f;
        }
        crash.depth = motion.position.z + 178.0f * kV; // of the nose, had it not been pressed in
        crash.stopSpeed = motion.velocity.z;
        crash.velocity = motion.velocity;
        crash.spin = motion.angularVelocity;
        crash.massAfter = body.TotalMass();
        return crash;
    }
};

} // namespace

TEST_CASE("The Lamborghini weighs what its materials weigh", "[destruction][crush]") {
    Lab lab;
    CHECK(CrushBody(std::move(lab.car), lab.materials).TotalMass() == Approx(1422.0).margin(60.0)); // the published dry weight
}

TEST_CASE("Against an iron wall the front of a car folds up as in a crash test", "[destruction][crush]") {
    // Full-width tests at 56 km/h (NCAP): the front gives way by 0.45 to 0.7 m, 30 to 50 g over a few milliseconds.
    Lab lab;
    lab.Wall(voxel::materials::Metal, 16);
    const Crash c = lab.Run(56.0f);
    WARN("56 km/h: " << c.depth << " m, peak " << c.peakG << " g, " << c.energy / 1000.0f << " kJ, " << c.seconds << " s, " << c.crumbs << " crumbs, slowest step " << c.slowestMs << " ms");
    CHECK(c.stopSpeed < 0.2f);
    CHECK(c.worldVoxels == 0); // iron does not care
    CHECK(c.depth > 0.35f);
    CHECK(c.depth < 0.8f);
    CHECK(c.peakG > 18.0f);
    CHECK(c.peakG < 60.0f);
    CHECK(c.massAfter == Approx(c.massBefore).epsilon(0.03)); // what is missing flew off as crumbs
    const f32 kinetic = 0.5f * static_cast<f32>(c.massBefore) * (56.0f / 3.6f) * (56.0f / 3.6f);
    CHECK(c.energy == Approx(kinetic).epsilon(0.03));
}

TEST_CASE("Faster and heavier cars fold up deeper; a bump does nothing", "[destruction][crush]") {
    Lab lab;
    lab.Wall(voxel::materials::Metal, 16);
    f32 last = 0.0f;
    for (const f32 kmh : {30.0f, 60.0f, 100.0f, 190.0f}) {
        const Crash c = lab.Run(kmh);
        WARN(kmh << " km/h: " << c.depth << " m, peak " << c.peakG << " g, " << c.energy / 1000.0f << " kJ, slowest step " << c.slowestMs << " ms");
        CHECK(c.depth > last);
        last = c.depth;
    }
    CHECK(lab.Run(2.0f).depth < 0.08f);
    const Crash light = lab.Run(60.0f), heavy = lab.Run(60.0f, 2.0f);
    WARN("60 km/h: " << light.depth << " m, twice the weight " << heavy.depth << " m");
    CHECK(heavy.depth > 1.1f * light.depth);
    CHECK(heavy.energy == Approx(2.0f * light.energy).epsilon(0.05));
}

TEST_CASE("A thin brick wall breaks out, a thick concrete one stops the car", "[destruction][crush]") {
    Lab lab;
    lab.Wall(voxel::materials::Brick, 5);
    const Crash slow = lab.Run(4.0f);
    CHECK(slow.worldVoxels == 0);
    const Crash fast = lab.Run(100.0f);
    WARN("12 cm of brick at 100 km/h: " << fast.worldVoxels << " voxels out, goes on with " << fast.stopSpeed * 3.6f << " km/h");
    CHECK(fast.worldVoxels > 1000);
    CHECK(fast.stopSpeed * 3.6f > 40.0f);

    Lab thick;
    thick.Wall(voxel::materials::Concrete, 30);
    CHECK(thick.Run(100.0f).stopSpeed < 0.2f);
}

TEST_CASE("Hit on one side only, the car is turned around", "[destruction][crush]") {
    Lab lab;
    lab.Wall(voxel::materials::Metal, 16, 12); // stands in the way of its right side (+x)
    const Crash c = lab.Run(80.0f);
    WARN("offset: spin " << c.spin.y << " rad/s, " << c.velocity.z * 3.6f << " km/h left");
    CHECK(c.spin.y > 0.5f); // the left side goes on: nose towards +x
}

TEST_CASE("What the car is made of (diagnostics)", "[.cardiag]") {
    Lab lab;
    const CrushBody body(std::move(lab.car), lab.materials);
    std::map<std::string, std::pair<size_t, f64>> byName;
    std::vector<f64> force(static_cast<size_t>(body.grid.size[2])), mass(force.size());
    for (size_t i = 0; i < body.mass.size(); ++i) {
        if (const auto m = body.grid.materials[i]; m != voxel::kAirMaterial) {
            auto& entry = byName[lab.materials.Find(m)->name];
            ++entry.first;
            entry.second += static_cast<f64>(body.mass[i]);
            const size_t z = i / static_cast<size_t>(body.grid.size[0]) % static_cast<size_t>(body.grid.size[2]);
            force[z] += static_cast<f64>(body.crush[i]) * 1.0e6 * static_cast<f64>(kV * kV);
            mass[z] += static_cast<f64>(body.mass[i]);
        }
    }
    for (const auto& [name, e] : byName) {
        std::printf("%-28s %7zu voxels %7.1f kg\n", name.c_str(), e.first, e.second);
    }
    for (size_t z = force.size(); z >= 6; z -= 6) {
        f64 f = 0.0, m = 0.0;
        for (size_t k = z - 6; k < z; ++k) {
            f += force[k] / 6.0;
            m += mass[k];
        }
        std::printf("%4.2f m behind the nose: %6.0f kN, %5.1f kg\n", static_cast<double>(force.size() - z) * 0.025, f / 1000.0, m);
    }
}

TEST_CASE("A car can run into a material that came after it", "[crush]") {
    // Something new put into the world in the editor: its materials were read past the end of the list.
    Lab lab;
    CrushSolver solver(lab.materials);
    voxel::MaterialDesc asphalt = *lab.materials.Find(voxel::materials::Concrete);
    asphalt.name = "new asphalt";
    asphalt.friction = 0.93f;
    const auto id = lab.materials.Register(asphalt);
    REQUIRE(id);
    solver.RefreshMaterials(lab.materials);
    CHECK(solver.Friction(*id) == 0.93f);

    lab.Wall(*id, 12);
    CrushBody body(voxel::DetachedCluster(lab.car), lab.materials);
    CrushMotion motion;
    motion.mass = static_cast<f32>(body.TotalMass());
    motion.position = {-42.0f * kV, 0.2f, -(178.0f * kV) - 0.05f};
    motion.centerOfMass = {0.0f, 0.65f, motion.position.z + 1.9f};
    motion.velocity = {0, 0, 10.0f};
    motion.inertia = {motion.mass * 1.5f, motion.mass * 1.7f, motion.mass * 0.35f};
    const auto r = solver.Step(lab.world, body, motion, 1.0f / 60.0f);
    CHECK(r.touched);
    CHECK(std::isfinite(r.energy));
    CHECK(std::isfinite(motion.velocity.z));
    CHECK(motion.velocity.z < 10.0f);
}
