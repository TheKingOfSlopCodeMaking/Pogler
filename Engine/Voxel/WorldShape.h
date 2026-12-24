#pragma once

#include <array>
#include <functional>
#include <memory>
#include <span>
#include <unordered_map>
#include <vector>

#include "Core/Types.h"
#include "Voxel/Coordinates.h"
#include "Voxel/Model.h"
#include "Voxel/Voxel.h"

namespace nova::voxel {

// Something that was put into the world as a whole: which voxels it fills there, chunk by chunk.
// Immutable, so any number of threads may use it at once.
class WorldShape {
public:
    virtual ~WorldShape() = default;
    // Writes its voxels in chunk `coord` over `out` (kChunkVolume entries, XZY); where it is empty, `out`
    // stays as it is. Returns whether anything was written.
    virtual bool Rasterize(ChunkCoord coord, std::span<MaterialId> out) const = 0;
    // Its material at one voxel, air where it is empty.
    [[nodiscard]] virtual MaterialId At(VoxelCoord v) const = 0;
    // The chunks it may have voxels in, each once.
    [[nodiscard]] const std::vector<ChunkCoord>& Chunks() const { return m_chunks; }

protected:
    std::vector<ChunkCoord> m_chunks;
};

// Where and how a thing stands: the middle of its base, and its turns about it.
struct ShapePose {
    std::array<f64, 3> position{};       // voxels
    std::array<f32, 3> degrees{};        // yaw (about y), pitch (about x), roll (about z); applied roll first, as
                                         // XMQuaternionRotationRollPitchYaw does
};

// Rotation as a matrix: columns are the turned axes. Quarter turns come out exact.
struct ShapeRotation {
    std::array<std::array<f64, 3>, 3> axis{}; // axis[a] = where the thing's own axis a points
    [[nodiscard]] static ShapeRotation From(const std::array<f32, 3>& degrees);
    [[nodiscard]] std::array<f64, 3> Turn(const std::array<f64, 3>& v) const;     // own -> world
    [[nodiscard]] std::array<f64, 3> TurnBack(const std::array<f64, 3>& v) const; // world -> own
    [[nodiscard]] bool IsStraight() const; // whole quarter turns: voxels land exactly on voxels
};

// The eight corners of a turned box of `size` voxels.
[[nodiscard]] std::array<std::array<f64, 3>, 8> ShapeCorners(const ShapePose& pose, const std::array<u32, 3>& size);
// How far the lowest corner lies below the pose's position (>= 0): lift it by this to stand on the ground.
[[nodiscard]] f64 ShapeSink(const std::array<f32, 3>& degrees, const std::array<u32, 3>& size);

// A model, turned any way. `ids` = material per voxel value (RegisterModelPalette).
[[nodiscard]] std::unique_ptr<WorldShape> MakeModelShape(std::shared_ptr<const VoxelModel> model, std::vector<MaterialId> ids,
                                                         const ShapePose& pose);

// A platform with hills on it: grass over earth and rock, bare rock where it is steep, snow on the
// tops if it gets high enough. Its edge is a low wall at `base`, so that it can be walked onto.
struct ReliefSettings {
    f32 width = 20.0f, depth = 20.0f; // meters, along x and z
    f32 base = 1.0f;                  // height of the edge, meters
    f32 hills = 4.0f;                 // the highest above the edge, about
    f32 scale = 9.0f;                 // from hill to hill, about
    u32 seed = 1;
    bool operator==(const ReliefSettings&) const = default;
};
inline constexpr f32 kReliefSmallest = 2.0f, kReliefLargest = 120.0f; // meters, of a side
inline constexpr f32 kReliefHighest = 25.0f;
// Within what can be built.
[[nodiscard]] ReliefSettings Clamped(ReliefSettings settings);
// The box it takes (voxels).
[[nodiscard]] std::array<u32, 3> ReliefSize(const ReliefSettings& settings);
// Takes a while for a large one (it computes all heights): not for the main thread.
[[nodiscard]] std::unique_ptr<WorldShape> MakeReliefShape(const ReliefSettings& settings, const ShapePose& pose);

// The line of a road through points: a smooth curve that passes each of them.
struct RoadStation {
    std::array<f64, 3> at{};  // voxels, y = the surface
    std::array<f64, 2> ahead{}; // unit direction in plan (x, z)
};
// Stations at equal distances (about `step` voxels in plan), first and last point included. Fewer than two
// points (or all in one place) give none.
[[nodiscard]] std::vector<RoadStation> LayRoad(std::span<const std::array<f64, 3>> points, f64 step);

// What a road is made of (Models/highway): the deck is laid along the line, its length again and again.
struct RoadParts {
    struct Part {
        std::shared_ptr<const VoxelModel> model;
        std::vector<MaterialId> ids;
    };
    Part deck; // its surface is `surface` voxels above its base, the middle of its width on the line
    Part pier; // stretched to the height it needs
    Part lamp; // on the barrier to the left
    f64 surface = 36.0;
};
struct RoadSettings {
    std::vector<std::array<f64, 3>> points; // voxels, y = the surface
    bool piers = true;
    bool lamps = true;
};
// `ground`: height of the ground (voxels) that piers stand on. `bottom`: of the world; the chunks under a pier
// belong to the road down to there. Not for the main thread if it is long.
[[nodiscard]] std::unique_ptr<WorldShape> MakeRoadShape(const RoadParts& parts, const RoadSettings& settings,
                                                        const std::function<i32(f64 x, f64 z)>& ground, i32 bottom);

} // namespace nova::voxel
