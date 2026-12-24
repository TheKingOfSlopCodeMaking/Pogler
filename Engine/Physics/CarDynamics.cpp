#include "Physics/CarDynamics.h"

#include <algorithm>
#include <cmath>

using namespace DirectX;

namespace nova::physics {
namespace {

constexpr f32 kGravity = 9.81f;
constexpr f32 kAirDensity = 1.2f;
constexpr f32 kSubStep = 1.0f / 480.0f;
constexpr f32 kRadPerRpm = XM_2PI / 60.0f;

// Tyre: friction over slip after Pacejka, F = grip x load x sin(C atan(B slip)). Slip is the speed of
// the rubber over the road relative to the speed of the car; the most grip is at about 11 %.
constexpr f32 kTyreB = 13.0f;
constexpr f32 kTyreC = 1.5f;
constexpr f32 kLoadSensitivity = 0.08f; // a tyre with twice its load grips 8 % less per newton
constexpr f32 kCreepSpeed = 1.2f;       // m/s: below, slip is relative to this

f32 Dot(FXMVECTOR a, FXMVECTOR b) { return XMVectorGetX(XMVector3Dot(a, b)); }

} // namespace

XMVECTOR InverseInertia(const MassProperties& mass, FXMVECTOR rotation, FXMVECTOR v) {
    const XMVECTOR axes = XMQuaternionMultiply(XMLoadFloat4(&mass.frame), rotation);
    return XMVector3Rotate(XMVectorDivide(XMVector3InverseRotate(v, axes), XMVectorSetW(XMLoadFloat3(&mass.inertia), 1.0f)), axes);
}

CarDynamics::CarDynamics(const CarSpec& spec, const MassProperties& mass) : m_spec(spec) {
    // How the weight is spread over the wheels when it stands on a level road.
    const auto& w = m_spec.wheels;
    const f32 frontZ = (w[0].hub.z + w[1].hub.z) * 0.5f, rearZ = (w[2].hub.z + w[3].hub.z) * 0.5f;
    const f32 front = std::clamp((mass.center.z - rearZ) / (frontZ - rearZ), 0.0f, 1.0f);
    for (size_t i = 0; i < 4; ++i) {
        const size_t other = i ^ 1;
        const f32 side = std::clamp((mass.center.x - w[other].hub.x) / (w[i].hub.x - w[other].hub.x), 0.0f, 1.0f);
        m_wheels[i].restLoad = mass.mass * kGravity * (w[i].front ? front : 1.0f - front) * side;
    }
}

f32 CarDynamics::EngineTorque(f32 rpm) const {
    const auto& t = m_spec.torque;
    for (size_t i = 1; i < t.size(); ++i) {
        if (rpm <= t[i][0]) {
            return std::lerp(t[i - 1][1], t[i][1], (rpm - t[i - 1][0]) / (t[i][0] - t[i - 1][0]));
        }
    }
    return 0.0f;
}

void CarDynamics::Shift(f32 speed, f32 drive, f32 dt) {
    m_shifting = std::max(m_shifting - dt, 0.0f);
    if (speed < 0.5f && drive < 0.0f) {
        m_gear = -1;
    } else if (m_gear < 0 && (drive > 0.0f || speed > 0.5f)) {
        m_gear = 1;
    }
    const f32 radius = m_spec.wheels[2].radius;
    const auto rpmIn = [&](f32 ratio) { return std::abs(speed) / radius * ratio / kRadPerRpm; };
    const f32 ratio = m_gear < 0 ? m_spec.reverseGear : m_spec.gears[static_cast<size_t>(m_gear - 1)];
    if (m_gear > 0 && m_shifting <= 0.0f) {
        const i32 last = static_cast<i32>(m_spec.gears.size());
        // Up near the limit under power, earlier when it only rolls along.
        const f32 up = drive > 0.6f ? m_spec.maxRpm - 150.0f : 4500.0f;
        i32 gear = m_gear;
        if (gear < last && rpmIn(ratio) > up) {
            ++gear;
        } else if (gear > 1 && rpmIn(m_spec.gears[static_cast<size_t>(gear - 2)]) < up * 0.86f) {
            --gear;
        }
        if (gear != m_gear) {
            m_gear = gear;
            m_shifting = m_spec.shiftSeconds;
        }
    }
    const f32 now = m_gear < 0 ? m_spec.reverseGear : m_spec.gears[static_cast<size_t>(m_gear - 1)];
    // Standing still or slow, the clutch slips.
    m_rpm = m_engineRuns ? std::clamp(rpmIn(now), std::abs(drive) > 0.1f ? std::lerp(m_spec.idleRpm, m_spec.launchRpm, std::abs(drive)) : m_spec.idleRpm,
                                      m_spec.maxRpm)
                         : 0.0f;
}

void CarDynamics::Step(const RigidMotion& motion, const MassProperties& mass, const CarControls& controls, f32 dt, const GroundProbe& probe,
                       std::vector<AppliedImpulse>& out) {
    XMVECTOR rotation = XMQuaternionNormalize(XMLoadFloat4(&motion.rotation));
    XMVECTOR center = XMLoadFloat3(&motion.centerOfMass);
    XMVECTOR v = XMLoadFloat3(&motion.linearVelocity);
    XMVECTOR w = XMLoadFloat3(&motion.angularVelocity);
    const XMVECTOR localCenter = XMLoadFloat3(&mass.center);
    const f32 speed = Dot(v, XMVector3Rotate(XMVectorSet(0, 0, 1, 0), rotation));

    // The pedals: "back" brakes while it rolls ahead, and the other way round.
    const f32 drive = std::clamp(controls.drive, -1.0f, 1.0f);
    const bool braking = drive != 0.0f && speed * drive < -0.5f;
    Shift(speed, braking ? 0.0f : drive, dt);
    const f32 pedal = braking ? std::abs(drive) : 0.0f;
    const f32 throttle = braking || !m_engineRuns ? 0.0f : drive;

    // Steering: at speed a driver turns the wheel no further than the tyres can follow.
    const f32 wheelbase = std::abs(m_spec.wheels[0].hub.z - m_spec.wheels[2].hub.z);
    const f32 limit = std::min(XMConvertToRadians(m_spec.steerDegrees), std::atan(wheelbase * 1.1f * kGravity / std::max(speed * speed, 1.0f)) + 0.035f);
    m_steer += std::clamp(std::clamp(controls.steer, -1.0f, 1.0f) * limit - m_steer, -2.2f * dt, 2.2f * dt);

    // The ground under each wheel, once per step: the highest point its round tread would touch.
    struct Contact {
        bool near = false;
        f32 lift = 0.0f; // of the hub, when the tyre just touches
        f32 grip = 1.0f;
    };
    std::array<Contact, 4> contacts{};
    const XMVECTOR up0 = XMVector3Rotate(XMVectorSet(0, 1, 0, 0), rotation);
    const XMVECTOR origin0 = XMLoadFloat3(&motion.position);
    for (size_t i = 0; i < 4; ++i) {
        WheelState& s = m_wheels[i];
        const CarSpec::Wheel& wheel = m_spec.wheels[i];
        s.steer = wheel.front ? m_steer : 0.0f;
        if (s.lost) {
            continue;
        }
        const XMVECTOR heading = XMVector3Rotate(XMVectorSet(std::sin(s.steer), 0, std::cos(s.steer), 0), rotation);
        const XMVECTOR top = XMVectorAdd(XMVectorAdd(origin0, XMVector3Rotate(XMLoadFloat3(&wheel.hub), rotation)), XMVectorScale(up0, 2.0f * m_spec.travel));
        XMFLOAT3 down;
        XMStoreFloat3(&down, XMVectorNegate(up0));
        for (const f32 part : {0.0f, 0.45f, -0.45f, 0.8f, -0.8f}) {
            XMFLOAT3 from;
            XMStoreFloat3(&from, XMVectorAdd(top, XMVectorScale(heading, part * wheel.radius)));
            const f32 drop = wheel.radius * std::sqrt(1.0f - part * part);
            if (const auto hit = probe(from, down, 3.0f * m_spec.travel + wheel.radius + 0.6f)) {
                const f32 lift = 2.0f * m_spec.travel - (hit->distance - drop);
                if (!contacts[i].near || lift > contacts[i].lift) {
                    contacts[i] = {true, lift, hit->grip};
                }
            }
        }
    }

    struct Sum {
        XMVECTOR impulse = XMVectorZero();
    };
    std::array<Sum, 4> sums{};
    XMVECTOR air = XMVectorZero();
    const int steps = std::max(1, static_cast<int>(std::ceil(dt / kSubStep - 1e-3f)));
    const f32 h = dt / static_cast<f32>(steps);
    const f32 ratio = m_gear < 0 ? -m_spec.reverseGear : m_spec.gears[static_cast<size_t>(m_gear - 1)];
    for (int step = 0; step < steps; ++step) {
        const XMVECTOR up = XMVector3Rotate(XMVectorSet(0, 1, 0, 0), rotation);
        XMVECTOR force = XMVectorSet(0, -kGravity * mass.mass, 0, 0);
        XMVECTOR torque = XMVectorZero();
        const f32 airSpeed = XMVectorGetX(XMVector3Length(v));
        const XMVECTOR wind = XMVectorSubtract(XMVectorScale(v, -0.5f * kAirDensity * m_spec.dragArea * airSpeed),
                                               XMVectorScale(up, 0.5f * kAirDensity * m_spec.downforceArea * airSpeed * airSpeed));
        air = XMVectorAdd(air, XMVectorScale(wind, h));
        force = XMVectorAdd(force, wind);
        for (size_t i = 0; i < 4; ++i) {
            WheelState& s = m_wheels[i];
            const CarSpec::Wheel& wheel = m_spec.wheels[i];
            if (s.lost) {
                continue;
            }
            const XMVECTOR arm = XMVector3Rotate(XMVectorSubtract(XMLoadFloat3(&wheel.hub), localCenter), rotation);
            // Away from the ground, not along its own upright: a car that squats while it drives does not rise.
            const f32 rise = XMVectorGetY(XMVectorAdd(v, XMVector3Cross(w, arm))) / std::max(XMVectorGetY(up), 0.3f);
            Contact& c = contacts[i];
            c.lift -= rise * h;
            const bool touches = c.near && c.lift > -m_spec.travel;
            f32 load = 0.0f;
            if (touches) {
                const f32 corner = s.restLoad / kGravity;
                const f32 omega = XM_2PI * m_spec.rideHertz;
                load = s.restLoad + corner * omega * omega * c.lift - 2.0f * m_spec.damping * corner * omega * rise;
                if (c.lift > m_spec.travel) { // the rubber stop
                    load += 12.0f * corner * omega * omega * (c.lift - m_spec.travel) - 2.0f * corner * omega * std::min(rise, 0.0f);
                }
                load = std::clamp(load, 0.0f, 25.0f * s.restLoad);
            }
            s.lift = touches ? std::min(c.lift, 1.5f * m_spec.travel) : -m_spec.travel;
            s.load = load;

            // Tyre: forces along and across the wheel, in the plane of the road.
            const XMVECTOR ground = XMVectorSet(0, 1, 0, 0);
            const XMVECTOR axle = XMVector3Rotate(XMVectorSet(std::cos(s.steer), 0, -std::sin(s.steer), 0), rotation);
            const XMVECTOR ahead = XMVector3Normalize(XMVector3Cross(axle, ground));
            const XMVECTOR side = XMVector3Cross(ground, ahead);
            const XMVECTOR point = XMVectorAdd(arm, XMVectorScale(up, s.lift - wheel.radius));
            const XMVECTOR pv = XMVectorAdd(v, XMVector3Cross(w, point));
            const f32 along = Dot(pv, ahead), across = Dot(pv, side);
            const f32 grip = c.grip * (1.0f - kLoadSensitivity * std::clamp(load / std::max(s.restLoad, 1.0f) - 1.0f, -1.0f, 2.0f));
            const f32 reference = std::max(std::abs(along), kCreepSpeed);
            const auto tyre = [&](f32 spin) { // along, across
                const f32 sx = (spin * wheel.radius - along) / reference, sy = -across / reference;
                const f32 slip = std::sqrt(sx * sx + sy * sy);
                const f32 pull = slip > 1e-6f ? grip * load * std::sin(kTyreC * std::atan(kTyreB * slip)) / slip : 0.0f;
                return std::pair{pull * sx, pull * sy};
            };
            // Engine and brakes, with the traction control and anti-lock brakes of the real car: no more
            // torque than the tyre can pass on.
            const f32 most = 0.97f * grip * load * wheel.radius;
            f32 turning = 0.0f;
            if (m_shifting <= 0.0f && m_engineRuns) {
                const f32 share = (wheel.front ? m_spec.frontShare : 1.0f - m_spec.frontShare) * 0.5f;
                const bool limited = m_rpm >= m_spec.maxRpm && std::abs(s.spin * ratio) / kRadPerRpm >= m_spec.maxRpm;
                const f32 engine = throttle != 0.0f ? (limited ? 0.0f : std::abs(throttle) * EngineTorque(m_rpm) * m_spec.efficiency)
                                                    : (std::abs(s.spin) > 2.0f && !braking ? -std::copysign(45.0f, s.spin * ratio) : 0.0f);
                turning = std::clamp(engine * ratio * share, -most, most);
            }
            f32 brake = std::min(pedal * m_spec.brakeTorque * (wheel.front ? 1.0f : 0.6f), most);
            if (controls.handbrake && !wheel.front) {
                brake = m_spec.brakeTorque; // locks them
            }
            brake += m_spec.rollingResistance * load * wheel.radius;
            // Its speed after this step, from the forces that act then: the tyre is far too stiff for
            // anything else. (Bisection; brakes push towards standing still.)
            const auto excess = [&](f32 spin) {
                const f32 resist = spin > 0.0f ? brake : spin < 0.0f ? -brake : 0.0f;
                return wheel.inertia * (spin - s.spin) - h * (turning - resist - tyre(spin).first * wheel.radius);
            };
            f32 low = std::min({s.spin, along / wheel.radius, 0.0f}) - 1.0f - h * (std::abs(turning) + brake) / wheel.inertia;
            f32 high = std::max({s.spin, along / wheel.radius, 0.0f}) + 1.0f + h * (std::abs(turning) + brake) / wheel.inertia;
            for (int k = 0; k < 22; ++k) {
                const f32 middle = 0.5f * (low + high);
                (excess(middle) > 0.0f ? high : low) = middle;
            }
            s.spin = 0.5f * (low + high);
            if (low <= 0.0f && high >= 0.0f) {
                s.spin = 0.0f;
            }
            s.angle = std::remainder(s.angle + s.spin * h, XM_2PI);
            const auto [fx, fy] = tyre(s.spin);
            s.slip = load > 0.0f ? std::hypot(s.spin * wheel.radius - along, across) : 0.0f;

            const XMVECTOR f = XMVectorAdd(XMVectorScale(ground, load), XMVectorAdd(XMVectorScale(ahead, fx), XMVectorScale(side, fy)));
            force = XMVectorAdd(force, f);
            torque = XMVectorAdd(torque, XMVector3Cross(point, f));
            sums[i].impulse = XMVectorAdd(sums[i].impulse, XMVectorScale(f, h));
        }
        v = XMVectorAdd(v, XMVectorScale(force, h / mass.mass));
        w = XMVectorAdd(w, XMVectorScale(InverseInertia(mass, rotation, torque), h));
        center = XMVectorAdd(center, XMVectorScale(v, h));
        rotation = XMQuaternionNormalize(XMVectorAdd(rotation, XMVectorScale(XMQuaternionMultiply(rotation, XMVectorSetW(w, 0.0f)), 0.5f * h)));
    }

    const XMVECTOR start = XMQuaternionNormalize(XMLoadFloat4(&motion.rotation));
    for (size_t i = 0; i < 4; ++i) {
        if (!m_wheels[i].lost && m_wheels[i].load > 0.0f) {
            const CarSpec::Wheel& wheel = m_spec.wheels[i];
            const XMVECTOR point = XMVectorAdd(XMVectorAdd(origin0, XMVector3Rotate(XMLoadFloat3(&wheel.hub), start)),
                                               XMVectorScale(up0, m_wheels[i].lift - wheel.radius));
            XMStoreFloat3(&out.emplace_back().point, point);
            XMStoreFloat3(&out.back().impulse, sums[i].impulse);
        }
    }
    out.push_back({motion.centerOfMass, {}});
    XMStoreFloat3(&out.back().impulse, air);
}

} // namespace nova::physics
