#include "Runtime/FireEffects.h"

#include <algorithm>
#include <cmath>

#include "Voxel/VoxelConstants.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr f32 kVoxel = voxel::kDefaultVoxelSize;

XMFLOAT3 Along(const XMFLOAT3& p, const XMFLOAT3& d, f32 t) { return {p.x + d.x * t, p.y + d.y * t, p.z + d.z * t}; }
XMFLOAT3 Scale(const XMFLOAT3& d, f32 t) { return {d.x * t, d.y * t, d.z * t}; }
f32 Dot(const XMFLOAT3& a, const XMFLOAT3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

} // namespace

f32 FireEffects::Random(f32 low, f32 high) {
    m_random ^= m_random << 13;
    m_random ^= m_random >> 17;
    m_random ^= m_random << 5;
    return low + (high - low) * static_cast<f32>(m_random >> 8) / 16'777'216.0f;
}

XMFLOAT3 FireEffects::RandomDirection() {
    const f32 y = Random(-1.0f, 1.0f), a = Random(0.0f, XM_2PI), r = std::sqrt(1.0f - y * y);
    return {r * std::cos(a), y, r * std::sin(a)};
}

void FireEffects::Add(Kind kind, const XMFLOAT3& position, const XMFLOAT3& velocity, f32 life, f32 size, f32 drag, f32 lift) {
    if (m_particles.size() >= kMaxParticles) {
        return;
    }
    const XMFLOAT3 axis = RandomDirection();
    XMFLOAT4 rotation;
    XMStoreFloat4(&rotation, XMQuaternionRotationAxis(XMLoadFloat3(&axis), Random(0.0f, XM_2PI)));
    const auto origin = [&] { return static_cast<i16>(Random(0.0f, 4000.0f)); };
    m_particles.push_back({position, velocity, rotation, 0.0f, life, size, drag, lift, kind, {origin(), origin(), origin()}});
}

void FireEffects::Launch(const XMFLOAT3& muzzle, const XMFLOAT3& tail, const XMFLOAT3& direction) {
    const auto spread = [&](f32 along, f32 aside) {
        const XMFLOAT3 r = RandomDirection();
        return XMFLOAT3{direction.x * along + r.x * aside, direction.y * along + r.y * aside, direction.z * along + r.z * aside};
    };
    for (int i = 0; i < 26; ++i) {
        Add(Kind::Fire, tail, spread(-Random(2.0f, 8.0f), 1.0f), Random(0.1f, 0.24f), Random(1.5f, 4.0f), 7.0f, 0.5f);
    }
    for (int i = 0; i < 22; ++i) { // little: the camera looks through it
        Add(Kind::Dust, tail, spread(-Random(1.5f, 5.0f), 1.6f), Random(0.25f, 0.6f), Random(1.5f, 3.5f), 5.0f, 0.8f);
    }
    for (int i = 0; i < 16; ++i) {
        Add(i < 7 ? Kind::Fire : Kind::Dust, muzzle, spread(Random(0.5f, 4.0f), 1.2f), Random(0.12f, i < 7 ? 0.22f : 0.7f),
            Random(2.0f, 5.0f), 6.0f, 0.4f);
    }
    m_flashes.push_back({{muzzle, 7.0f, {30.0f, 17.0f, 7.0f}}, 0.0f, 0.16f});
}

void FireEffects::Trail(const XMFLOAT3& nozzle, const XMFLOAT3& direction) {
    const XMFLOAT3 r = RandomDirection();
    Add(Kind::Dust, nozzle, {r.x * 0.5f - direction.x, r.y * 0.5f - direction.y, r.z * 0.5f - direction.z}, Random(0.7f, 1.5f),
        Random(3.5f, 6.5f), 2.5f, 0.25f);
    Add(Kind::Fire, nozzle, Scale(direction, Random(4.0f, 12.0f)), Random(0.06f, 0.14f), Random(2.0f, 4.0f), 3.0f, 0.0f);
}

void FireEffects::Explosion(const XMFLOAT3& center, const XMFLOAT3& out, f32 radius, bool water) {
    // Most of it leaves on the open side.
    const auto open = [&] {
        XMFLOAT3 d = RandomDirection();
        if (const f32 into = Dot(d, out); into < -0.2f) {
            d = Along(d, out, -2.0f * into);
        }
        return d;
    };
    const XMFLOAT3 start = Along(center, out, 0.15f * radius);
    const f32 big = radius / 1.5f;
    for (int i = 0; i < (water ? 60 : 130); ++i) {
        const XMFLOAT3 d = open();
        const f32 speed = Random(2.0f, 11.0f) * big;
        Add(Kind::Fire, Along(start, d, Random(0.0f, 0.3f) * radius), Scale(d, speed), Random(0.35f, 0.95f), Random(5.0f, 13.0f) * big, 5.0f, 1.8f);
    }
    for (int i = 0; i < (water ? 35 : 120); ++i) {
        const XMFLOAT3 d = open();
        Add(Kind::Smoke, Along(start, d, Random(0.1f, 0.5f) * radius), Scale(d, Random(1.0f, 5.0f) * big), Random(1.5f, 3.4f),
            Random(4.0f, 11.0f) * big, 2.6f, 0.9f);
    }
    for (int i = 0; i < (water ? 15 : 70); ++i) {
        Add(Kind::Spark, start, Scale(open(), Random(6.0f, 17.0f)), Random(0.5f, 1.6f), Random(1.0f, 2.2f), 0.5f, -9.8f);
    }
    if (water) {
        for (int i = 0; i < 170; ++i) { // a column of water
            const f32 a = Random(0.0f, XM_2PI), aside = Random(0.0f, 2.4f);
            Add(Kind::Spray, center, {std::cos(a) * aside, Random(3.0f, 10.0f) - aside, std::sin(a) * aside}, Random(0.7f, 1.9f),
                Random(2.0f, 6.0f), 0.4f, -9.8f);
        }
    } else {
        // Dust racing outward along the surface.
        const XMVECTOR n = XMLoadFloat3(&out);
        const XMVECTOR u = XMVector3Normalize(XMVector3Cross(n, std::abs(out.y) < 0.9f ? XMVectorSet(0, 1, 0, 0) : XMVectorSet(1, 0, 0, 0)));
        const XMVECTOR w = XMVector3Cross(n, u);
        for (int i = 0; i < 44; ++i) {
            const f32 a = static_cast<f32>(i) * XM_2PI / 44.0f;
            const XMVECTOR around = XMVectorAdd(XMVectorScale(u, std::cos(a)), XMVectorScale(w, std::sin(a)));
            XMFLOAT3 v;
            XMStoreFloat3(&v, XMVectorAdd(XMVectorScale(around, Random(8.0f, 12.0f) * big), XMVectorScale(n, Random(0.2f, 1.2f))));
            Add(Kind::Dust, start, v, Random(0.5f, 1.1f), Random(4.0f, 8.0f), 4.0f, 0.4f);
        }
    }
    m_flashes.push_back({{Along(center, out, 0.5f), 9.0f * radius, {150.0f, 82.0f, 30.0f}}, 0.0f, 0.55f});
}

void FireEffects::Update(f64 deltaSeconds) {
    const f32 dt = static_cast<f32>(std::min(deltaSeconds, 0.1));
    std::erase_if(m_particles, [&](Particle& p) {
        p.age += dt;
        const f32 keep = std::exp(-p.drag * dt);
        p.velocity = {p.velocity.x * keep, p.velocity.y * keep + p.lift * dt, p.velocity.z * keep};
        p.position = Along(p.position, p.velocity, dt);
        return p.age >= p.life;
    });
    std::erase_if(m_flashes, [&](Flash& f) { return (f.age += dt) >= f.life; });
}

FireEffects::Paint FireEffects::PaintAt(Kind kind, f32 t) {
    switch (kind) {
    case Kind::Fire:
        return t < 0.15f ? Paint::White : t < 0.38f ? Paint::Yellow : t < 0.62f ? Paint::Orange : t < 0.8f ? Paint::Red : Paint::SmokeDark;
    case Kind::Smoke: return t < 0.5f ? Paint::SmokeDark : Paint::SmokeGrey;
    case Kind::Spark: return t < 0.4f ? Paint::Yellow : t < 0.75f ? Paint::Orange : Paint::Red;
    case Kind::Dust: return t < 0.35f ? Paint::SmokeLight : Paint::SmokeGrey;
    case Kind::Spray: return Paint::Spray;
    }
    return Paint::SmokeGrey;
}

void FireEffects::Gather(const XMFLOAT3& camera, std::vector<RubbleInstance>& out) const {
    for (const Particle& p : m_particles) {
        const f32 t = p.age / p.life;
        // Puffs up quickly, then dwindles.
        const f32 grown = p.kind == Kind::Spark ? 1.0f : 0.45f + 0.55f * std::min(t * 5.0f, 1.0f);
        const f32 left = 1.0f - std::max(t - 0.45f, 0.0f) / 0.55f;
        const f32 distance = std::hypot(p.position.x - camera.x, p.position.y - camera.y, p.position.z - camera.z);
        const f32 size = p.size * grown * left * std::clamp((distance - 0.6f) / 1.2f, 0.0f, 1.0f);
        if (size < 0.15f) {
            continue;
        }
        const f32 whole = std::min(std::ceil(size), 255.0f);
        RubbleInstance r;
        r.position = r.previous = {p.position.x / kVoxel, p.position.y / kVoxel, p.position.z / kVoxel};
        r.rotation = r.previousRotation = PackRotation(p.rotation);
        r.colorOrigin = p.colorOrigin;
        r.material = m_paints[static_cast<size_t>(PaintAt(p.kind, t))];
        r.size = {static_cast<u8>(whole), static_cast<u8>(whole), static_cast<u8>(whole)};
        r.shrink = static_cast<u8>(std::clamp((1.0f - size / whole) * 255.0f, 0.0f, 254.0f));
        out.push_back(r);
    }
}

void FireEffects::GatherLights(std::vector<FlashLight>& out) const {
    for (const Flash& f : m_flashes) {
        const f32 left = 1.0f - f.age / f.life;
        FlashLight l = f.light;
        l.color = Scale(l.color, left * left);
        out.push_back(l);
    }
}

} // namespace nova
