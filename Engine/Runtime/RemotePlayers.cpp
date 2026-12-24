#include "Runtime/RemotePlayers.h"

#include <algorithm>
#include <cmath>

#include "Core/Log.h"
#include "Core/Time.h"
#include "Renderer/Renderer.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr RenderObjectId kFirstObject = RenderObjectId{1} << 43;
constexpr RenderObjectId kPerPlayer = 64;
constexpr RenderObjectId kLauncherObjects = 16, kCarObjects = 32;
constexpr f32 kRocketBlast = 1.2f; // meters, how large its fire is
constexpr f32 kJump = 6.0f;        // meters between two states: it was put somewhere else

RenderObjectId ObjectsOf(PlayerId id) { return kFirstObject + kPerPlayer * id; }

XMFLOAT3 Lerp(const XMFLOAT3& a, const XMFLOAT3& b, f32 t) {
    return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t};
}
XMFLOAT4 Slerp(const XMFLOAT4& a, const XMFLOAT4& b, f32 t) {
    XMFLOAT4 q;
    XMStoreFloat4(&q, XMQuaternionNormalize(XMQuaternionSlerp(XMLoadFloat4(&a), XMLoadFloat4(&b), t)));
    return q;
}
f32 LerpAngle(f32 a, f32 b, f32 t) { return a + std::remainder(b - a, XM_2PI) * t; }
PlayerState::Pose Lerp(const PlayerState::Pose& a, const PlayerState::Pose& b, f32 t) {
    return {Lerp(a.position, b.position, t), Slerp(a.rotation, b.rotation, t)};
}
f32 Distance(const XMFLOAT3& a, const XMFLOAT3& b) { return std::hypot(a.x - b.x, a.y - b.y, a.z - b.z); }

ObjectTransform Transform(const PlayerState::Pose& p) { return {{p.position.x, p.position.y, p.position.z}, p.rotation, {}}; }
constexpr ObjectTransform kNowhere{{0.0, -1000.0, 0.0}, {0, 0, 0, 1}, {}};

} // namespace

PlayerState Between(const PlayerState& a, const PlayerState& b, f32 t) {
    PlayerState s = b;
    if (Distance(a.hips, b.hips) > kJump) {
        return t < 1.0f ? a : b;
    }
    s.hips = Lerp(a.hips, b.hips, t);
    s.orientation = Slerp(a.orientation, b.orientation, t);
    s.action.speed = std::lerp(a.action.speed, b.action.speed, t);
    s.action.stride = LerpAngle(a.action.stride, b.action.stride, t);
    s.action.moveYaw = LerpAngle(a.action.moveYaw, b.action.moveYaw, t);
    s.action.time = std::lerp(a.action.time, b.action.time, t);
    s.action.lookPitch = std::lerp(a.action.lookPitch, b.action.lookPitch, t);
    s.action.lookYaw = LerpAngle(a.action.lookYaw, b.action.lookYaw, t);
    if (a.action.swing >= 0.0f && b.action.swing >= a.action.swing) {
        s.action.swing = std::lerp(a.action.swing, b.action.swing, t);
    }
    if (b.action.sinceShot >= a.action.sinceShot) {
        s.action.sinceShot = std::lerp(a.action.sinceShot, b.action.sinceShot, t);
    }
    if (a.car && b.car && Distance(a.car->body.position, b.car->body.position) <= kJump) {
        s.car->body = Lerp(a.car->body, b.car->body, t);
        for (size_t i = 0; i < 4; ++i) {
            s.car->wheels[i] = Lerp(a.car->wheels[i], b.car->wheels[i], t);
        }
    }
    return s;
}

void StateBuffer::Add(f64 now, const PlayerState& state) {
    m_states.push_back({now, state});
    // One that is older than what is shown is still needed to come from.
    while (m_states.size() > 2 && m_states[1].at <= now - kDelaySeconds) {
        m_states.erase(m_states.begin());
    }
    if (m_states.size() > 64) {
        m_states.erase(m_states.begin());
    }
}

std::optional<PlayerState> StateBuffer::At(f64 now) const {
    if (m_states.empty()) {
        return std::nullopt;
    }
    const f64 at = now - kDelaySeconds;
    for (size_t i = 0; i + 1 < m_states.size(); ++i) {
        const Timed &a = m_states[i], &b = m_states[i + 1];
        if (at < b.at) {
            const f64 span = b.at - a.at;
            return Between(a.state, b.state, span > 0.0 ? static_cast<f32>(std::clamp((at - a.at) / span, 0.0, 1.0)) : 1.0f);
        }
    }
    return m_states.back().state;
}

RemotePlayers::~RemotePlayers() { Clear(); }

RemotePlayers::Body* RemotePlayers::Find(PlayerId id) {
    if (const auto at = m_bodies.find(id); at != m_bodies.end()) {
        return at->second.rig ? &at->second : nullptr;
    }
    Body& body = m_bodies[id]; // stays without a rig if that fails: not tried again
    const Stopwatch clock;
    auto rig = HeroRig::Create(m_models.hero, m_materials, m_renderer, ObjectsOf(id));
    if (!rig) {
        NOVA_LOG_WARN("Player {} cannot be shown: {}", id, rig.error().message);
        return nullptr;
    }
    body.rig = std::move(*rig);
    if (!m_models.launcher.empty()) {
        if (auto launcher = RocketLauncher::Create(m_models.launcher, m_materials, m_renderer, ObjectsOf(id) + kLauncherObjects)) {
            body.launcher = std::move(*launcher);
            body.launcher->PickUp();
        }
    }
    NOVA_LOG_INFO("Player {}: body made in {:.1f} ms", id, clock.Elapsed() * 1000.0);
    return &body;
}

void RemotePlayers::SetState(PlayerId id, const PlayerState& state) {
    if (Body* body = Find(id)) {
        body->states.Add(m_now, state);
    }
}

void RemotePlayers::Fire(PlayerId id, const RocketShot& shot) {
    if (Body* body = Find(id); body && body->launcher) {
        body->launcher->Fire(shot.from, shot.direction, true);
    }
}

void RemotePlayers::Remove(PlayerId id) {
    const auto at = m_bodies.find(id);
    if (at == m_bodies.end()) {
        return;
    }
    if (at->second.hasCar) {
        for (RenderObjectId i = 0; i < 5; ++i) {
            m_renderer.RemoveObject(ObjectsOf(id) + kCarObjects + i);
        }
    }
    m_bodies.erase(at);
}

void RemotePlayers::Clear() {
    while (!m_bodies.empty()) {
        Remove(m_bodies.begin()->first);
    }
}

void RemotePlayers::Update(f64 deltaSeconds, const RocketFlight::FirstHit& firstHit, const RocketFlight::WaterSurface& surface) {
    m_now += deltaSeconds;
    m_lastDelta = deltaSeconds;
    for (auto& [id, body] : m_bodies) {
        body.shown = body.states.At(m_now);
        if (body.launcher) {
            const auto blasts = body.launcher->Update(deltaSeconds, firstHit, surface,
                                                      [](const voxel::VoxelSpacePoint&) { return std::optional<f64>{}; });
            for (const RocketFlight::Blast& blast : blasts) {
                body.launcher->ShowBlast(blast, kRocketBlast);
            }
        }
    }
}

void RemotePlayers::ShowCar(PlayerId id, Body& body) {
    const RenderObjectId first = ObjectsOf(id) + kCarObjects;
    const std::optional<PlayerState::CarPose>& car = body.shown->car;
    if (!car || !m_models.car) {
        if (body.hasCar) {
            for (RenderObjectId i = 0; i < 5; ++i) {
                m_renderer.SetObjectTransform(first + i, kNowhere);
            }
        }
        return;
    }
    if (!body.hasCar) {
        body.hasCar = true;
        const auto upload = [&](RenderObjectId object, const ObjectMeshes& meshes) {
            for (const auto& [coord, mesh] : meshes) {
                voxel::ChunkMeshData copy = mesh;
                m_renderer.UploadObjectMesh(object, coord, std::move(copy));
            }
        };
        upload(first, m_models.car->body.meshes);
        for (size_t i = 0; i < 4; ++i) {
            upload(first + 1 + i, m_models.car->wheels[i].meshes);
        }
    }
    m_renderer.SetObjectTransform(first, Transform(car->body));
    for (size_t i = 0; i < 4; ++i) {
        m_renderer.SetObjectTransform(first + 1 + i, car->lost[i] ? kNowhere : Transform(car->wheels[i]));
    }
}

void RemotePlayers::Show(const XMFLOAT3& camera, std::vector<RubbleInstance>& particles) {
    for (auto& [id, body] : m_bodies) {
        if (!body.rig || !body.shown) {
            continue;
        }
        const PlayerState& s = *body.shown;
        const f32 t = 1.0f - std::exp(-static_cast<f32>(m_lastDelta) * (s.action.swing >= 0.0f ? 40.0f : 16.0f));
        body.pose = Blend(body.pose, PoseFor(s.action), t);
        if (s.visible) {
            body.rig->Show(s.hips, s.orientation, body.pose);
        } else {
            body.rig->Hide();
        }
        if (body.launcher) {
            const bool seen = s.visible && s.carriesLauncher;
            body.launcher->Show(seen ? HeroRig::PlaceLauncher(s.hips, s.orientation, body.pose) : kNowhere, camera, particles);
        }
        ShowCar(id, body);
    }
}

void RemotePlayers::GatherLights(std::vector<FlashLight>& out) const {
    for (const auto& [id, body] : m_bodies) {
        if (body.launcher) {
            body.launcher->GatherLights(out);
        }
    }
}

std::vector<RemotePlayers::Head> RemotePlayers::Heads() const {
    std::vector<Head> heads;
    for (const auto& [id, body] : m_bodies) {
        if (body.rig && body.shown) {
            const XMFLOAT3& h = body.shown->hips;
            heads.push_back({id, {h.x, h.y + 1.15f, h.z}});
        }
    }
    return heads;
}

} // namespace nova
