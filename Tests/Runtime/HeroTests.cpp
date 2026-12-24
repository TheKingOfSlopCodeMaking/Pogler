#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <cmath>

#include "Runtime/HeroRig.h"
#include "Runtime/PlayScript.h"
#include "Voxel/Model.h"

using namespace nova;
using namespace DirectX;
using Catch::Approx;

namespace {

// World height of a point of a part, given in the part's voxels.
XMFLOAT3 PointOf(const ObjectTransform& part, XMFLOAT3 voxels) {
    XMFLOAT3 p;
    XMStoreFloat3(&p, XMVector3Rotate(XMVectorScale(XMLoadFloat3(&voxels), 0.025f), XMLoadFloat4(&part.rotation)));
    return {p.x + static_cast<f32>(part.position[0]), p.y + static_cast<f32>(part.position[1]), p.z + static_cast<f32>(part.position[2])};
}

} // namespace

TEST_CASE("The character stands on its feet, person-sized, and stays in one piece while running", "[runtime][hero]") {
    const XMFLOAT4 straight{0, 0, 0, 1};
    HeroAction action;
    HeroPose pose = PoseFor(action);
    auto parts = HeroRig::Place({0, pose.hipHeight, 0}, straight, pose);
    const f32 top = PointOf(parts[0], {12, 15, 12}).y;
    CHECK(top > 1.6f);
    CHECK(top < 1.85f);
    f32 forwardLeft = -1, forwardRight = -1;
    for (int i = 0; i < 40; ++i) {
        action.speed = 4.4f;
        action.stride = static_cast<f32>(i) * XM_2PI / 40.0f;
        action.swing = i % 2 == 0 ? static_cast<f32>(i) * 0.0125f : -1.0f;
        pose = PoseFor(action);
        parts = HeroRig::Place({0, pose.hipHeight, 0}, straight, pose);
        const XMFLOAT3 left = PointOf(parts[8], {12, 0, 12}), right = PointOf(parts[9], {12, 0, 12}); // soles
        CHECK(std::min(left.y, right.y) == Approx(0.0f).margin(0.02));
        forwardLeft = std::max(forwardLeft, left.z);
        forwardRight = std::max(forwardRight, right.z);
        for (size_t side = 0; side < 2; ++side) {
            const XMFLOAT3 a = PointOf(parts[6 + side], {12, 3, 12}), b = PointOf(parts[8 + side], {12, 18, 12}); // knee
            CHECK(std::hypot(a.x - b.x, a.y - b.y, a.z - b.z) < 0.002f);
            const XMFLOAT3 c = PointOf(parts[2 + side], {12, 2, 12}), d = PointOf(parts[4 + side], {12, 18, 12}); // elbow
            CHECK(std::hypot(c.x - d.x, c.y - d.y, c.z - d.z) < 0.002f);
        }
        const XMFLOAT3 hand = PointOf(parts[5], {12, 4, 12}), grip = PointOf(parts[10], {12, 4, 12});
        CHECK(std::hypot(hand.x - grip.x, hand.y - grip.y, hand.z - grip.z) < 0.002f);
    }
    CHECK(forwardLeft == Approx(forwardRight).margin(0.05)); // both legs take the same steps
    CHECK(forwardLeft > 0.4f);
}

TEST_CASE("The hammer comes down in front of the character", "[runtime][hero]") {
    HeroAction action;
    const auto head = [&](f32 seconds) {
        action.swing = seconds;
        const HeroPose pose = PoseFor(action);
        return PointOf(HeroRig::Place({0, pose.hipHeight, 0}, {0, 0, 0, 1}, pose)[10], {12, 16, 12});
    };
    CHECK(head(0.15f).y > 1.6f);                        // raised
    const XMFLOAT3 hit = head(kHammerStrikeSeconds);
    CHECK(hit.z > 0.5f);                                // in front
    CHECK(hit.y < head(0.15f).y - 0.3f);
}

TEST_CASE("A part cut from a model keeps its voxels and materials", "[voxel][model]") {
    voxel::VoxelModel model;
    model.size = {4, 3, 2};
    model.voxels.assign(24, 0);
    model.voxels[model.Index(2, 1, 1)] = 1;
    model.voxels[model.Index(0, 0, 0)] = 1;
    const std::vector<voxel::MaterialId> ids{0, 77};
    const auto part = voxel::CutFromModel(model, ids, {1, 1, 0}, {4, 9, 2});
    CHECK(part.size == std::array<i32, 3>{3, 2, 2});
    CHECK(part.voxelCount == 1);
    CHECK(part.materials[part.Index(1, 0, 1)] == 77);
}

TEST_CASE("A play script presses keys for their time and does the rest once", "[runtime][play]") {
    auto script = PlayScript::Parse("W+Shift 0.2, look 90 -10, E, LMB+D 0.1,wait 0.1, shot");
    REQUIRE(script);
    CHECK(script->Next(0.1).input.forward == 1.0f);
    CHECK(script->Next(0.1).input.sprint);
    const auto look = script->Next(0.1).input;
    CHECK(look.yaw == Approx(XM_PIDIV2));
    CHECK(look.forward == 0.0f);
    CHECK(script->Next(0.1).input.use);
    const auto hit = script->Next(0.1).input;
    CHECK(hit.strike);
    CHECK(hit.right == 1.0f);
    CHECK_FALSE(script->Next(0.1).input.strike);
    CHECK_FALSE(script->Done());
    CHECK(script->Next(0.1).shot);
    CHECK(script->Done());
    for (const char* bad : {"Q 1", "W x", "W -1", "look 5", "W 1 2"}) {
        CHECK_FALSE(PlayScript::Parse(bad));
    }
}

TEST_CASE("A play script opens the chat and says things once", "[runtime][play]") {
    auto script = PlayScript::Parse("say -tp 1 2, T, wait 0.1");
    REQUIRE(script);
    CHECK(script->Next(0.05).say == "-tp 1 2");
    std::string later;
    int opened = 0;
    while (!script->Done()) {
        const auto frame = script->Next(0.05);
        later += frame.say;
        opened += frame.chat ? 1 : 0;
    }
    CHECK(later.empty());
    CHECK(opened == 1);
    CHECK_FALSE(PlayScript::Parse("say"));
}
