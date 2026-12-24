#pragma once

#include <array>
#include <functional>
#include <optional>
#include <utility>

#include "Core/Types.h"
#include "Voxel/VoxelRaycast.h"

namespace nova {

// What a walking character can bump into. Voxel units throughout.
struct CharacterSurroundings {
    std::function<bool(i32 x, i32 y, i32 z)> solid;
    std::function<std::optional<f32>(f64 x, f64 y, f64 z)> waterSurface;
    // Distance along a unit ray to the first loose object (debris, a boat), if any.
    std::function<std::optional<f64>(const voxel::VoxelSpacePoint& from, const voxel::VoxelSpacePoint& direction, f64 reach)> objectDistance;
};

struct CharacterInput {
    f64 moveX = 0.0, moveZ = 0.0; // world direction, length 0..1
    bool sprint = false;
    bool jump = false; // held: jumps, or climbs a ledge it faces (also out of the water)
};

// Moves a person-sized box through the voxel world: walks up steps, falls, jumps, climbs ledges up
// to about chest height, swims. Does not know about rendering or input devices.
class CharacterMotion {
public:
    static constexpr f64 kHalfWidth = 7.0;  // 35 cm wide
    static constexpr i32 kHeight = 71;      // 1.78 m
    static constexpr i32 kStepHeight = 10;  // 25 cm without jumping

    enum class State : u8 { Ground, Air, Swimming, Climbing };

    void Place(const voxel::VoxelSpacePoint& feet);
    void Update(f64 deltaSeconds, const CharacterInput& input, const CharacterSurroundings& world);

    [[nodiscard]] const voxel::VoxelSpacePoint& Feet() const { return m_feet; }
    [[nodiscard]] const std::array<f64, 3>& Velocity() const { return m_velocity; } // voxels per second
    [[nodiscard]] State CurrentState() const { return m_state; }
    [[nodiscard]] bool OnObject() const { return m_onObject; } // stands on something loose
    // Ran into something loose since the last call (direction of the push).
    [[nodiscard]] bool TakePush() { return std::exchange(m_pushed, false); }
    // What it stands on moves (voxels per second).
    void SetCarrier(const std::array<f64, 3>& velocity) { m_carrier = velocity; }

    // Could the character stand with its feet there?
    [[nodiscard]] static bool Fits(const voxel::VoxelSpacePoint& feet, const CharacterSurroundings& world);

private:
    void Step(f64 dt, const CharacterInput& input, const CharacterSurroundings& world);
    bool MoveAxis(int axis, f64 distance, const CharacterSurroundings& world, bool mayStep);
    [[nodiscard]] bool SupportedBelow(const CharacterSurroundings& world) const;
    [[nodiscard]] std::optional<f64> ObjectBelow(const CharacterSurroundings& world, f64 reach) const;
    bool StartClimb(const CharacterInput& input, const CharacterSurroundings& world, std::optional<f32> surface);

    voxel::VoxelSpacePoint m_feet{};
    std::array<f64, 3> m_velocity{};
    std::array<f64, 3> m_carrier{};
    State m_state = State::Air;
    bool m_onObject = false;
    bool m_pushed = false;
    bool m_jumpHeld = false;
    voxel::VoxelSpacePoint m_climbTo{};
};

} // namespace nova
