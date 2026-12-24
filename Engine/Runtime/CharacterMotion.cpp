#include "Runtime/CharacterMotion.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace nova {
namespace {

constexpr f64 kMeter = 40.0;
constexpr f64 kRunSpeed = 4.4 * kMeter;
constexpr f64 kSprintSpeed = 6.8 * kMeter;
constexpr f64 kSwimSpeed = 1.9 * kMeter;
constexpr f64 kGravity = 9.81 * kMeter;
constexpr f64 kJumpSpeed = 4.3 * kMeter; // almost a meter high
constexpr f64 kMaxFall = 40.0 * kMeter;
constexpr f64 kClimbSpeed = 2.6 * kMeter;
constexpr f64 kSwimDepth = 48.0;  // where the ground is lost
constexpr f64 kFloatDepth = 57.0; // feet below the surface: head and shoulders out
constexpr f64 kClimbHeight = 56.0;
constexpr f64 kSmall = 1e-6;

struct Range {
    i32 low, high; // exclusive
};
Range Cells(f64 low, f64 high) {
    return {static_cast<i32>(std::floor(low + kSmall)), static_cast<i32>(std::ceil(high - kSmall))};
}

bool AnySolid(const Range& x, const Range& y, const Range& z, const CharacterSurroundings& world) {
    for (i32 iy = y.low; iy < y.high; ++iy) {
        for (i32 iz = z.low; iz < z.high; ++iz) {
            for (i32 ix = x.low; ix < x.high; ++ix) {
                if (world.solid(ix, iy, iz)) {
                    return true;
                }
            }
        }
    }
    return false;
}

std::array<Range, 3> Box(const voxel::VoxelSpacePoint& feet) {
    constexpr f64 w = CharacterMotion::kHalfWidth;
    return {Cells(feet[0] - w, feet[0] + w), Cells(feet[1], feet[1] + CharacterMotion::kHeight), Cells(feet[2] - w, feet[2] + w)};
}

} // namespace

bool CharacterMotion::Fits(const voxel::VoxelSpacePoint& feet, const CharacterSurroundings& world) {
    const auto box = Box(feet);
    return !AnySolid(box[0], box[1], box[2], world);
}

void CharacterMotion::Place(const voxel::VoxelSpacePoint& feet) {
    m_feet = feet;
    m_velocity = {};
    m_carrier = {};
    m_state = State::Air;
    m_onObject = false;
}

void CharacterMotion::Update(f64 deltaSeconds, const CharacterInput& input, const CharacterSurroundings& world) {
    f64 left = std::min(deltaSeconds, 0.1);
    while (left > 1e-9) {
        const f64 dt = std::min(left, 1.0 / 60.0);
        Step(dt, input, world);
        left -= dt;
    }
}

bool CharacterMotion::SupportedBelow(const CharacterSurroundings& world) const {
    const auto box = Box(m_feet);
    const i32 y = static_cast<i32>(std::floor(m_feet[1] - 0.01));
    return AnySolid(box[0], {y, y + 1}, box[2], world);
}

// The highest loose surface under the feet (its height), looking from the knees down.
std::optional<f64> CharacterMotion::ObjectBelow(const CharacterSurroundings& world, f64 reach) const {
    if (!world.objectDistance) {
        return std::nullopt;
    }
    constexpr f64 knee = 14.0;
    std::optional<f64> best;
    for (const auto& [dx, dz] : {std::pair{0.0, 0.0}, {5.0, 5.0}, {5.0, -5.0}, {-5.0, 5.0}, {-5.0, -5.0}}) {
        if (const auto d = world.objectDistance({m_feet[0] + dx, m_feet[1] + knee, m_feet[2] + dz}, {0, -1, 0}, knee + reach)) {
            best = std::max(best.value_or(-1e300), m_feet[1] + knee - *d);
        }
    }
    return best;
}

// Returns false if something was in the way.
bool CharacterMotion::MoveAxis(int axis, f64 distance, const CharacterSurroundings& world, bool mayStep) {
    const size_t a = static_cast<size_t>(axis);
    if (axis != 1 && world.objectDistance && std::abs(distance) > kSmall) {
        // Loose things stop it from the knees up.
        voxel::VoxelSpacePoint direction{};
        direction[a] = distance > 0.0 ? 1.0 : -1.0;
        const f64 reach = kHalfWidth + std::abs(distance);
        f64 room = reach;
        for (const f64 height : {15.0, 24.0, 33.0, 42.0, 51.0, 60.0, 69.0}) {
            if (const auto d = world.objectDistance({m_feet[0], m_feet[1] + height, m_feet[2]}, direction, reach)) {
                room = std::min(room, *d);
            }
        }
        if (room < reach) {
            m_pushed = true;
            distance = std::copysign(std::max(room - kHalfWidth, 0.0), distance);
            m_velocity[a] *= 0.5;
        }
    }
    f64 left = distance;
    while (std::abs(left) > kSmall) {
        const f64 step = std::clamp(left, -1.0, 1.0);
        voxel::VoxelSpacePoint next = m_feet;
        next[a] += step;
        const auto from = Box(m_feet);
        auto to = Box(next);
        const auto whole = to;
        // Only the voxels it newly enters.
        if (step > 0.0) {
            to[a].low = std::max(to[a].low, from[a].high);
        } else {
            to[a].high = std::min(to[a].high, from[a].low);
        }
        if (to[a].low < to[a].high && AnySolid(to[0], to[1], to[2], world)) {
            bool climbed = false;
            if (mayStep && axis != 1) {
                for (i32 up = 1; up <= kStepHeight && !climbed; ++up) {
                    const i32 y = static_cast<i32>(std::floor(m_feet[1] + kSmall)) + up;
                    if (!AnySolid(whole[0], {y, y + kHeight}, whole[2], world)) {
                        next[1] = y;
                        climbed = true;
                    }
                }
            }
            if (!climbed) {
                // Up to the wall.
                const f64 half = axis == 1 ? 0.0 : kHalfWidth;
                if (axis == 1) {
                    m_feet[1] = step > 0.0 ? static_cast<f64>(from[1].high) - kHeight : static_cast<f64>(from[1].low);
                } else {
                    m_feet[a] = step > 0.0 ? static_cast<f64>(from[a].high) - half : static_cast<f64>(from[a].low) + half;
                }
                return false;
            }
        }
        m_feet = next;
        left -= step;
    }
    return true;
}

// A ledge in front that it can pull itself onto?
bool CharacterMotion::StartClimb(const CharacterInput& input, const CharacterSurroundings& world, std::optional<f32> surface) {
    const f64 length = std::hypot(input.moveX, input.moveZ);
    if (length < 0.2) {
        return false;
    }
    const f64 dx = input.moveX / length, dz = input.moveZ / length;
    const f64 base = m_state == State::Swimming && surface ? static_cast<f64>(*surface) : m_feet[1];
    const f64 x = m_feet[0] + dx * (kHalfWidth + 6.0), z = m_feet[2] + dz * (kHalfWidth + 6.0);
    const i32 lowest = static_cast<i32>(std::ceil(m_feet[1])) + kStepHeight + 1;
    for (i32 y = lowest; y <= static_cast<i32>(base + kClimbHeight); ++y) {
        const auto box = Box({x, static_cast<f64>(y), z});
        if (AnySolid(box[0], {y - 1, y}, box[2], world) && !AnySolid(box[0], box[1], box[2], world)) {
            // Room above its head on the way up.
            const auto here = Box(m_feet);
            if (AnySolid(here[0], {here[1].high, y + kHeight}, here[2], world)) {
                return false;
            }
            m_climbTo = {x, static_cast<f64>(y), z};
            m_state = State::Climbing;
            m_velocity = {};
            return true;
        }
    }
    return false;
}

void CharacterMotion::Step(f64 dt, const CharacterInput& input, const CharacterSurroundings& world) {
    if (m_state == State::Climbing) {
        const f64 up = m_climbTo[1] - m_feet[1];
        const f64 step = kClimbSpeed * dt;
        if (up > step) {
            m_feet[1] += step;
        } else {
            m_feet[1] = m_climbTo[1];
            const f64 dx = m_climbTo[0] - m_feet[0], dz = m_climbTo[2] - m_feet[2];
            const f64 d = std::hypot(dx, dz);
            if (d <= step || !Fits(m_climbTo, world)) {
                if (d <= step) {
                    m_feet = m_climbTo;
                }
                m_state = State::Air;
            } else {
                m_feet[0] += dx / d * step;
                m_feet[2] += dz / d * step;
            }
        }
        return;
    }
    if (!Fits(m_feet, world)) { // something was built into it: up and out
        for (i32 up = 1; up <= 60; ++up) {
            if (Fits({m_feet[0], std::floor(m_feet[1]) + up, m_feet[2]}, world)) {
                m_feet[1] = std::floor(m_feet[1]) + up;
                break;
            }
        }
    }

    const auto surface = world.waterSurface ? world.waterSurface(m_feet[0], m_feet[1] + 1.0, m_feet[2]) : std::nullopt;
    const f64 depth = surface ? static_cast<f64>(*surface) - m_feet[1] : 0.0;
    const bool wasGrounded = m_state == State::Ground;
    if (depth > kSwimDepth && !m_onObject) {
        m_state = State::Swimming;
    } else if (m_state == State::Swimming) {
        m_state = State::Air;
    }

    // Horizontal speed.
    const bool swimming = m_state == State::Swimming;
    f64 speed = swimming ? kSwimSpeed * (input.sprint ? 1.4 : 1.0) : input.sprint ? kSprintSpeed : kRunSpeed;
    if (!swimming && depth > 0.0) {
        speed *= 1.0 - 0.6 * std::min(depth / kSwimDepth, 1.0); // wading
    }
    const f64 blend = 1.0 - std::exp(-dt * (swimming ? 4.0 : wasGrounded ? 12.0 : 2.5));
    m_velocity[0] += (input.moveX * speed - m_velocity[0]) * blend;
    m_velocity[2] += (input.moveZ * speed - m_velocity[2]) * blend;

    const bool jumpPressed = input.jump && !m_jumpHeld;
    m_jumpHeld = input.jump;
    if (input.jump && StartClimb(input, world, surface)) {
        return;
    }
    if (swimming) {
        const f64 target = std::clamp((depth - kFloatDepth) * 4.0, -2.0 * kMeter, 2.0 * kMeter);
        m_velocity[1] += (target - m_velocity[1]) * (1.0 - std::exp(-dt * 5.0));
    } else if (wasGrounded && jumpPressed) {
        m_velocity[1] = kJumpSpeed;
        m_state = State::Air;
        m_onObject = false;
    } else {
        m_velocity[1] = std::max(m_velocity[1] - kGravity * dt, -kMaxFall);
    }

    const std::array<f64, 3> carried = m_onObject ? m_carrier : std::array<f64, 3>{};
    const bool grounded = wasGrounded && m_state == State::Ground;
    if (!MoveAxis(0, (m_velocity[0] + carried[0]) * dt, world, grounded || swimming)) {
        m_velocity[0] = 0.0;
    }
    if (!MoveAxis(2, (m_velocity[2] + carried[2]) * dt, world, grounded || swimming)) {
        m_velocity[2] = 0.0;
    }
    if (swimming) {
        if (!MoveAxis(1, m_velocity[1] * dt, world, false)) {
            m_velocity[1] = 0.0;
        }
        return;
    }

    // Down (or up): onto the ground, a loose object, or through the air.
    m_onObject = false;
    f64 fall = m_velocity[1] * dt;
    if (fall <= 0.0) {
        const f64 snap = grounded ? static_cast<f64>(kStepHeight) : 0.0; // follow steps and slopes down
        const auto object = ObjectBelow(world, std::max(-fall, snap) + 0.5);
        const f64 before = m_feet[1];
        if (object && *object >= before + std::min(fall, -snap) - 0.5 && Fits({m_feet[0], *object, m_feet[2]}, world)) {
            m_feet[1] = *object;
            m_onObject = true;
        } else if (grounded) {
            if (SupportedBelow(world) || !MoveAxis(1, -snap, world, false)) {
                fall = 0.0;
            } else {
                m_feet[1] = before; // a real drop: fall off the edge
            }
        }
        if (m_onObject || (grounded && fall == 0.0)) {
            m_velocity[1] = 0.0;
            m_state = State::Ground;
            return;
        }
    }
    if (!MoveAxis(1, fall, world, false)) {
        m_state = fall < 0.0 ? State::Ground : State::Air;
        m_velocity[1] = 0.0;
    } else {
        m_state = State::Air;
    }
}

} // namespace nova
