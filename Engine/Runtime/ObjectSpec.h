#pragma once

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"
#include "Voxel/WorldShape.h"

namespace nova {

using ObjectId = u64; // unique among all players; 0 = none

// What an object in the world is and where: all it takes to build it again. As a line of text it goes
// into scene files, saved worlds and to other players:
//   model highway/lamp X Y Z YAW PITCH ROLL
//   relief X Y Z YAW PITCH ROLL WIDTH DEPTH BASE HILLS SCALE SEED
//   road PIERS LAMPS X Y Z  X Y Z ...
// Lengths are meters, angles degrees; X Y Z is the middle of the base, for a road a point of its surface.
struct ObjectSpec {
    enum class Kind : u8 { Model, Relief, Road };
    using Point = std::array<f32, 3>;
    static constexpr size_t kMaxRoadPoints = 64;
    static constexpr f32 kFarthest = 2000.0f; // meters from the middle of the world

    Kind kind = Kind::Model;
    std::string model; // a name in the library
    Point position{};
    std::array<f32, 3> degrees{}; // yaw, pitch, roll
    voxel::ReliefSettings relief;
    std::vector<Point> points; // of a road
    bool piers = true;
    bool lamps = true;

    bool operator==(const ObjectSpec&) const = default;

    // Whatever comes back is within the limits above.
    [[nodiscard]] static Result<ObjectSpec> Parse(std::string_view line);
    [[nodiscard]] std::string Text() const;
    [[nodiscard]] voxel::ShapePose Pose() const; // in voxels
    [[nodiscard]] std::string Title() const;     // for people
};

// "highway/lamp": letters, digits, '_', '-', and '/' between them. Never leads out of the library's folder.
[[nodiscard]] bool IsModelName(std::string_view name);

} // namespace nova
