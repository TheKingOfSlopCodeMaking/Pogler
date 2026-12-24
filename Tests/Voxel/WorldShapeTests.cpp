#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <DirectXMath.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <queue>
#include <set>

#include "Interop/ModelFile.h"
#include "Voxel/Chunk.h"
#include "Voxel/WorldShape.h"

using namespace nova;
using namespace nova::voxel;

namespace {

using Filled = std::map<std::tuple<i32, i32, i32>, MaterialId>;

// Every voxel of a shape, gathered chunk by chunk, and checked against At().
Filled Gather(const WorldShape& shape) {
    Filled filled;
    std::vector<MaterialId> buffer(static_cast<size_t>(kChunkVolume));
    u32 different = 0;
    for (const ChunkCoord& c : shape.Chunks()) {
        std::ranges::fill(buffer, kAirMaterial);
        const bool any = shape.Rasterize(c, buffer);
        const VoxelCoord o = ChunkOrigin(c);
        bool found = false;
        for (i32 y = 0; y < kChunkEdge; ++y) {
            for (i32 z = 0; z < kChunkEdge; ++z) {
                for (i32 x = 0; x < kChunkEdge; ++x) {
                    const MaterialId m = buffer[Chunk::Index(x, y, z)];
                    if ((x + 3 * y + 5 * z) % 7 == 0) {
                        different += m != shape.At({o.x + x, o.y + y, o.z + z}) ? 1u : 0u;
                    }
                    if (m != kAirMaterial) {
                        filled[{o.x + x, o.y + y, o.z + z}] = m;
                        found = true;
                    }
                }
            }
        }
        CHECK(any == found);
    }
    CHECK(different == 0);
    return filled;
}

size_t Pieces(const Filled& filled) { // that do not touch each other's faces
    std::set<std::tuple<i32, i32, i32>> left;
    for (const auto& [v, m] : filled) {
        left.insert(v);
    }
    size_t pieces = 0;
    while (!left.empty()) {
        ++pieces;
        std::queue<std::tuple<i32, i32, i32>> next;
        next.push(*left.begin());
        left.erase(left.begin());
        while (!next.empty()) {
            const auto [x, y, z] = next.front();
            next.pop();
            for (const auto& n : kFaceNormals) {
                if (const auto it = left.find({x + n[0], y + n[1], z + n[2]}); it != left.end()) {
                    next.push(*it);
                    left.erase(it);
                }
            }
        }
    }
    return pieces;
}

std::shared_ptr<VoxelModel> Box(u32 x, u32 y, u32 z) {
    auto model = std::make_shared<VoxelModel>();
    model->size = {x, y, z};
    model->palette.resize(2);
    model->voxels.assign(size_t{x} * y * z, 1);
    return model;
}

} // namespace

TEST_CASE("Turns are the ones the renderer makes", "[shape]") {
    const std::array<f32, 3> degrees{37.0f, -21.0f, 64.0f};
    const ShapeRotation r = ShapeRotation::From(degrees);
    const DirectX::XMVECTOR q = DirectX::XMQuaternionRotationRollPitchYaw(DirectX::XMConvertToRadians(degrees[1]),
                                                                         DirectX::XMConvertToRadians(degrees[0]), DirectX::XMConvertToRadians(degrees[2]));
    DirectX::XMFLOAT3 turned;
    DirectX::XMStoreFloat3(&turned, DirectX::XMVector3Rotate(DirectX::XMVectorSet(1, 2, 3, 0), q));
    const auto own = r.Turn({1, 2, 3});
    CHECK(own[0] == Catch::Approx(turned.x).margin(1e-5));
    CHECK(own[1] == Catch::Approx(turned.y).margin(1e-5));
    CHECK(own[2] == Catch::Approx(turned.z).margin(1e-5));
    const auto back = r.TurnBack(own);
    CHECK(back[2] == Catch::Approx(3.0));
    CHECK_FALSE(r.IsStraight());
    CHECK(ShapeRotation::From({90.0f, -180.0f, 270.0f}).IsStraight());
}

TEST_CASE("A model that is not turned lands where StampModel puts it", "[shape]") {
    auto model = Box(41, 20, 33);
    model->voxels[model->Index(3, 4, 5)] = 2;
    model->voxels[model->Index(6, 4, 5)] = 0;
    const std::vector<MaterialId> ids{0, 7, 9};
    const VoxelCoord corner{-50, 13, 27};
    const auto shape = MakeModelShape(model, ids, {{corner.x + 20.5, 13.0, corner.z + 16.5}, {}});
    const Filled filled = Gather(*shape);
    CHECK(filled.size() == 41u * 20u * 33u - 1u);
    CHECK(filled.at({corner.x + 3, corner.y + 4, corner.z + 5}) == 9);
    CHECK_FALSE(filled.contains({corner.x + 6, corner.y + 4, corner.z + 5}));
    CHECK(filled.contains({corner.x + 40, corner.y + 19, corner.z + 32}));
}

TEST_CASE("Quarter turns move every voxel and lose none", "[shape]") {
    const auto model = Box(12, 5, 30);
    for (const std::array<f32, 3> degrees : {std::array<f32, 3>{90, 0, 0}, {180, 0, 0}, {0, 90, 0}, {0, 0, -90}, {270, 180, 90}}) {
        const Filled filled = Gather(*MakeModelShape(model, {0, 7}, {{100.0, 50.0, -70.0}, degrees}));
        CHECK(filled.size() == 12u * 5u * 30u);
    }
}

TEST_CASE("A thin sheet stays in one piece whichever way it is turned", "[shape]") {
    const auto sheet = Box(40, 1, 40);
    for (const std::array<f32, 3> degrees : {std::array<f32, 3>{45, 0, 0}, {0, 45, 0}, {30, 35, 20}, {10, 80, -33}, {71, 13, 45}}) {
        const Filled filled = Gather(*MakeModelShape(sheet, {0, 7}, {{0.0, 100.0, 0.0}, degrees}));
        CHECK(Pieces(filled) == 1);
        CHECK(filled.size() > 1500);
        CHECK(filled.size() < 4200); // thicker, but not a slab
    }
}

TEST_CASE("The lift puts the lowest corner of a turned thing on the ground", "[shape]") {
    const auto model = Box(20, 30, 10);
    const std::array<f32, 3> degrees{25.0f, 40.0f, -65.0f};
    const f64 lift = ShapeSink(degrees, model->size);
    i32 lowest = 1000;
    for (const auto& [v, m] : Gather(*MakeModelShape(model, {0, 7}, {{0.0, 64.0 + lift, 0.0}, degrees}))) {
        lowest = std::min(lowest, std::get<1>(v));
    }
    CHECK(lowest >= 63);
    CHECK(lowest <= 65);
    CHECK(ShapeSink({90, 0, 0}, model->size) == 0.0);
}

TEST_CASE("A platform has hills inside and an even edge to walk onto", "[shape]") {
    const ReliefSettings settings{.width = 10.0f, .depth = 8.0f, .base = 0.5f, .hills = 3.0f, .scale = 4.0f, .seed = 5};
    CHECK(ReliefSize(settings) == std::array<u32, 3>{400, 140, 320});
    const auto shape = MakeReliefShape(settings, {{200.0, 0.0, 160.0}, {}});
    const auto top = [&](i32 x, i32 z) {
        for (i32 y = 139; y >= 0; --y) {
            if (shape->At({x, y, z}) != kAirMaterial) {
                return y + 1;
            }
        }
        return 0;
    };
    i32 highest = 0, steepest = 0;
    for (i32 x = 0; x < 400; ++x) {
        CHECK(top(x, 0) == 20);
        CHECK(top(x, 319) == 20);
        for (i32 z = 0; z < 319; z += 9) {
            highest = std::max(highest, top(x, z));
            steepest = std::max(steepest, std::abs(top(x, z + 1) - top(x, z)));
        }
    }
    CHECK(highest > 60);  // more than a meter of hill
    CHECK(highest <= 140);
    CHECK(steepest <= 6);
    CHECK(shape->At({200, 0, 160}) != kAirMaterial); // no hollow
    // The same settings give the same hills everywhere, other seeds others.
    const auto again = MakeReliefShape(settings, {{200.0, 0.0, 160.0}, {}});
    ReliefSettings otherSeed = settings;
    otherSeed.seed = 6;
    const auto other = MakeReliefShape(otherSeed, {{200.0, 0.0, 160.0}, {}});
    u32 differentAgain = 0, differentOther = 0;
    for (i32 x = 20; x < 380; x += 7) {
        differentAgain += shape->At({x, 50, 150}) != again->At({x, 50, 150}) ? 1u : 0u;
        for (i32 y = 20; y < 100; y += 5) {
            differentOther += shape->At({x, y, 150}) != other->At({x, y, 150}) ? 1u : 0u;
        }
    }
    CHECK(differentAgain == 0);
    CHECK(differentOther > 10);
}

TEST_CASE("A road's line passes all of its points", "[shape][road]") {
    const std::vector<std::array<f64, 3>> points{{0, 100, 0}, {900, 140, 300}, {1000, 100, 1500}, {-400, 180, 2000}};
    const auto line = LayRoad(points, 16.0);
    REQUIRE(line.size() > 100);
    for (const auto& p : points) {
        f64 nearest = 1e9;
        for (const RoadStation& s : line) {
            nearest = std::min(nearest, std::hypot(s.at[0] - p[0], s.at[1] - p[1], s.at[2] - p[2]));
        }
        CHECK(nearest < 10.0);
    }
    f64 sharpest = 1.0;
    for (size_t i = 1; i < line.size(); ++i) {
        sharpest = std::min(sharpest, line[i].ahead[0] * line[i - 1].ahead[0] + line[i].ahead[1] * line[i - 1].ahead[1]);
        const f64 step = std::hypot(line[i].at[0] - line[i - 1].at[0], line[i].at[2] - line[i - 1].at[2]);
        CHECK(step > 10.0);
        CHECK(step < 20.0);
    }
    CHECK(sharpest > 0.9); // a curve, no corner
    CHECK(LayRoad(std::vector<std::array<f64, 3>>{{1, 2, 3}, {1, 2, 3}}, 16.0).empty());
}

TEST_CASE("A bent motorway is whole, as wide as a straight one, and stands on piers", "[shape][road]") {
    const std::filesystem::path folder = std::filesystem::path(NOVA_PROJECT_DIR) / "Models" / "highway";
    MaterialRegistry materials = MaterialRegistry::CreateDefault();
    RoadParts parts;
    for (const auto& [part, name] : {std::pair{&parts.deck, "deck.rhai"}, {&parts.pier, "pier.rhai"}, {&parts.lamp, "lamp.rhai"}}) {
        auto model = interop::LoadModel(folder / name);
        REQUIRE(model);
        part->ids = *RegisterModelPalette(materials, *model);
        part->model = std::make_shared<const VoxelModel>(std::move(*model));
    }
    RoadSettings settings{.points = {{0, 100, 0}, {200, 130, 700}, {900, 100, 1300}}};
    const auto road = MakeRoadShape(parts, settings, [](f64, f64) { return -88; }, -128);
    REQUIRE_FALSE(road->Chunks().empty());
    // The surface has no gaps: across every station from barrier to barrier.
    u32 gaps = 0, tested = 0;
    for (const RoadStation& s : LayRoad(settings.points, 7.0)) {
        for (f64 side = -170.0; side <= 170.0; side += 5.0) {
            const i32 x = static_cast<i32>(std::floor(s.at[0] + s.ahead[1] * side)), z = static_cast<i32>(std::floor(s.at[2] - s.ahead[0] * side));
            bool solid = false;
            for (i32 y = static_cast<i32>(s.at[1]) - 12; y < static_cast<i32>(s.at[1]) + 8; ++y) {
                solid |= road->At({x, y, z}) != kAirMaterial;
            }
            ++tested;
            gaps += solid ? 0u : 1u;
        }
    }
    CHECK(tested > 5000);
    CHECK(gaps < tested / 50); // the very ends, where the line begins and stops
    // The first pier reaches the ground.
    const auto line = LayRoad(settings.points, 16.0);
    const RoadStation& at = line[32]; // 512 voxels along
    bool foot = false;
    for (i32 side = -140; side <= 140; ++side) {
        foot |= road->At({static_cast<i32>(std::floor(at.at[0] + at.ahead[1] * side)), -90, static_cast<i32>(std::floor(at.at[2] - at.ahead[0] * side))}) != kAirMaterial;
    }
    CHECK(foot);
    // Rasterizing agrees with At() (checked inside).
    std::vector<MaterialId> buffer(static_cast<size_t>(kChunkVolume));
    u32 wrong = 0;
    for (size_t i = 0; i < road->Chunks().size(); i += 37) {
        std::ranges::fill(buffer, kAirMaterial);
        road->Rasterize(road->Chunks()[i], buffer);
        const VoxelCoord o = ChunkOrigin(road->Chunks()[i]);
        for (i32 n = 0; n < kChunkVolume; n += 11) {
            const i32 x = n % 32, z = n / 32 % 32, y = n / 1024;
            wrong += buffer[static_cast<size_t>(n)] != road->At({o.x + x, o.y + y, o.z + z}) ? 1u : 0u;
        }
    }
    CHECK(wrong == 0);
}
