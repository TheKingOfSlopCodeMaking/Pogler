#include "Runtime/HeroRig.h"

#include <algorithm>
#include <cmath>

#include "Interop/ModelFile.h"
#include "Renderer/Renderer.h"
#include "Runtime/DebrisSystem.h"
#include "Runtime/RocketLauncher.h"
#include "Voxel/Model.h"
#include "Voxel/VoxelConstants.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr f32 kVoxel = voxel::kDefaultVoxelSize;
constexpr i32 kCell = 24; // the parts stand side by side in cells of this width, joint in the middle

enum Part : size_t { Head, Torso, UpperArmL, UpperArmR, ForearmL, ForearmR, ThighL, ThighR, ShinL, ShinR, Hammer };
struct PartInfo {
    i32 cell;
    f32 joint; // its height in the cell
};
constexpr std::array<PartInfo, HeroRig::kParts> kInfo{{{0, 2}, {1, 4}, {2, 14}, {2, 14}, {3, 18}, {3, 18}, {4, 20}, {4, 20}, {5, 18}, {5, 18}, {6, 4}}};

// Bones (voxels).
constexpr f32 kThigh = 17.0f, kShin = 18.0f;
constexpr f32 kUpperArm = 12.0f, kForearm = 14.0f;
constexpr f32 kNeck = 24.0f, kShoulder = 20.0f, kShoulderOut = 9.6f, kHipOut = 3.4f;

f32 Smooth(f32 t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}
f32 Mix(f32 a, f32 b, f32 t) { return a + (b - a) * t; }

// Lowest foot below the hips, meters.
f32 LegReach(const HeroPose& p) {
    f32 reach = 0.0f;
    for (const HeroPose::Leg& leg : p.legs) {
        reach = std::max(reach, kThigh * std::cos(leg.swing) + kShin * std::cos(leg.swing - leg.knee));
    }
    return reach * kVoxel;
}

XMVECTOR TurnX(f32 a) { return XMQuaternionRotationAxis(XMVectorSet(1, 0, 0, 0), a); }
XMVECTOR TurnY(f32 a) { return XMQuaternionRotationAxis(XMVectorSet(0, 1, 0, 0), a); }
XMVECTOR TurnZ(f32 a) { return XMQuaternionRotationAxis(XMVectorSet(0, 0, 1, 0), a); }
XMVECTOR XM_CALLCONV Along(FXMVECTOR from, f32 x, f32 y, f32 z, FXMVECTOR rotation) {
    return XMVectorAdd(from, XMVector3Rotate(XMVectorSet(x * kVoxel, y * kVoxel, z * kVoxel, 0), rotation));
}
// XMQuaternionMultiply(a, b): first a, then b.
XMVECTOR XM_CALLCONV TorsoTurn(const HeroPose& pose, FXMVECTOR body) {
    return XMQuaternionMultiply(XMQuaternionMultiply(TurnY(pose.twist), TurnX(pose.lean)), body);
}

// Both bones of an arm so that its hand is at `hand` (or as near as it gets), the elbow toward `pole`.
struct ArmTurns {
    XMVECTOR upper, fore;
};
ArmTurns XM_CALLCONV Reach(FXMVECTOR shoulder, FXMVECTOR hand, FXMVECTOR pole) {
    constexpr f32 kU = kUpperArm * kVoxel, kF = kForearm * kVoxel;
    const XMVECTOR to = XMVectorSubtract(hand, shoulder);
    const f32 distance = std::clamp(XMVectorGetX(XMVector3Length(to)), std::abs(kU - kF) + 0.01f, kU + kF - 0.002f);
    const XMVECTOR n = XMVector3Normalize(to);
    const f32 along = (kU * kU - kF * kF + distance * distance) / (2.0f * distance);
    const f32 aside = std::sqrt(std::max(kU * kU - along * along, 0.0f));
    const XMVECTOR out = XMVector3Normalize(XMVectorSubtract(pole, XMVectorScale(n, XMVectorGetX(XMVector3Dot(pole, n)))));
    const XMVECTOR elbow = XMVectorAdd(XMVectorScale(n, along), XMVectorScale(out, aside));
    const XMVECTOR u = XMVector3Normalize(elbow);
    const XMVECTOR f = XMVector3Normalize(XMVectorSubtract(XMVectorScale(n, distance), elbow));
    // The bones hang down (-y) and the elbow turns about x.
    const XMVECTOR x = XMVector3Normalize(XMVector3Cross(f, u));
    const auto turn = [&](FXMVECTOR down) {
        const XMVECTOR y = XMVectorNegate(down);
        XMMATRIX m = XMMatrixIdentity();
        m.r[0] = XMVectorSetW(x, 0);
        m.r[1] = XMVectorSetW(y, 0);
        m.r[2] = XMVectorSetW(XMVector3Cross(x, y), 0);
        return XMQuaternionRotationMatrix(m);
    };
    return {turn(u), turn(f)};
}

} // namespace

HeroPose PoseFor(const HeroAction& a) {
    HeroPose p;
    const f32 breath = std::sin(a.time * 1.9f);
    p.headPitch = std::clamp(a.lookPitch, -0.6f, 0.6f);
    p.headYaw = std::clamp(a.lookYaw, -1.1f, 1.1f);
    switch (a.kind) {
    case HeroAction::Kind::Ground: {
        // From standing over walking to running.
        const f32 run = std::clamp(a.speed / 4.4f, 0.0f, 1.45f);
        const f32 legs = 0.78f * std::min(run, 1.0f) + 0.22f * std::max(run - 1.0f, 0.0f);
        for (size_t i = 0; i < 2; ++i) {
            const f32 phase = a.stride + (i == 0 ? 0.0f : XM_PI);
            const f32 s = std::sin(phase), c = std::cos(phase);
            p.legs[i].swing = legs * s + 0.12f * run;
            // The leg folds while it comes forward.
            p.legs[i].knee = 0.06f + run * (0.22f + 1.25f * std::max(c, 0.0f) * std::max(c, 0.0f));
            p.legs[i].out = 0.03f;
            p.arms[i].swing = -0.95f * std::min(run, 1.15f) * s + 0.03f * breath;
            p.arms[i].elbow = Mix(0.12f, 1.45f, Smooth(run));
            p.arms[i].out = 0.10f + 0.05f * run;
        }
        p.lean = 0.24f * run;
        p.twist = 0.22f * std::min(run, 1.0f) * std::sin(a.stride);
        p.headPitch += p.lean * 0.7f;
        p.arms[1].elbow = std::max(p.arms[1].elbow, 0.35f); // holds the hammer
        break;
    }
    case HeroAction::Kind::Air:
        p.legs = {{{0.65f, 0.9f, 0.08f}, {-0.15f, 0.7f, 0.08f}}};
        p.arms = {{{-0.4f, 0.8f, 0.55f}, {0.5f, 1.0f, 0.45f}}};
        p.lean = 0.12f;
        break;
    case HeroAction::Kind::Swim: {
        const f32 move = std::clamp(a.speed / 1.6f, 0.0f, 1.0f);
        const f32 t = a.time * Mix(2.6f, 6.0f, move);
        p.lean = Mix(0.15f, 1.05f, move);
        p.headPitch += 0.75f * move;
        for (size_t i = 0; i < 2; ++i) {
            const f32 phase = t + (i == 0 ? 0.0f : XM_PI);
            p.legs[i] = {-0.75f * move + 0.35f * std::sin(phase * 1.5f), 0.35f + 0.25f * std::cos(phase * 1.5f), 0.1f};
            p.arms[i] = {Mix(0.7f, 1.5f, move) + Mix(0.25f, 1.1f, move) * std::sin(phase), Mix(0.7f, 0.45f, move), Mix(0.8f, 0.3f, move)};
        }
        break;
    }
    case HeroAction::Kind::Climb:
        p.legs = {{{1.1f, 1.6f, 0.1f}, {0.1f, 0.5f, 0.1f}}};
        p.arms = {{{2.5f, 0.5f, 0.1f}, {2.4f, 0.6f, 0.1f}}};
        p.lean = 0.25f;
        break;
    case HeroAction::Kind::Sit:
        p.legs = {{{1.7f, 1.1f, 0.06f}, {1.7f, 1.1f, 0.06f}}};
        p.arms = {{{0.95f, 0.75f, 0.0f}, {0.95f, 0.75f, 0.0f}}}; // at the wheel
        p.lean = -0.08f;
        break;
    }

    p.belt = a.launcher ? 1.0f : 0.0f;
    if (a.kind == HeroAction::Kind::Ground) {
        p.hipYaw = std::clamp(a.moveYaw, -XM_PIDIV2, XM_PIDIV2) * 0.75f;
    }
    if (a.launcher && (a.kind == HeroAction::Kind::Ground || a.kind == HeroAction::Kind::Air)) {
        const f32 t = std::max(a.sinceShot, 0.0f);
        const f32 kick = std::exp(-t * 7.0f) * (1.0f - std::exp(-t * 70.0f));
        const f32 load = t / launcher::kReloadSeconds;
        p.aim = 1.0f;
        p.aimPitch = std::clamp(a.lookPitch, -1.1f, 1.1f) + 0.28f * kick;
        p.aimYaw = std::clamp(a.lookYaw, -0.7f, 0.7f);
        p.recoil = 6.0f * kick;
        p.reach = Smooth((load - 0.12f) / 0.25f) * (1.0f - Smooth((load - 0.84f) / 0.14f));
        p.twist = 0.42f - 0.1f * p.reach;
        p.lean = p.lean * 0.5f - 0.2f * kick;
    }
    p.grip = a.kind == HeroAction::Kind::Sit ? 0.0f : 1.0f;
    if (a.swing >= 0.0f && a.swing < kHammerSwingSeconds) {
        // Up over the shoulder, down hard, back.
        constexpr f32 kUp = 0.15f;
        const f32 up = Smooth(a.swing / kUp);
        const f32 down = a.swing <= kUp ? 0.0f : std::pow(std::min((a.swing - kUp) / (kHammerStrikeSeconds - kUp), 1.0f), 1.6f);
        const f32 back = Smooth((a.swing - kHammerStrikeSeconds - 0.05f) / (kHammerSwingSeconds - kHammerStrikeSeconds - 0.05f));
        const HeroPose::Arm rest = p.arms[1];
        const auto path = [&](f32 r, f32 raised, f32 struck) { return Mix(Mix(Mix(r, raised, up), struck, down), r, back); };
        p.arms[1].swing = path(rest.swing, 2.5f, 1.15f);
        p.arms[1].elbow = path(rest.elbow, 0.9f, 0.25f);
        p.grip = path(p.grip, 0.0f, 0.0f);
        p.arms[1].out = path(rest.out, 0.25f, -0.05f);
        p.twist = path(p.twist, 0.4f, -0.45f);
        p.lean = path(p.lean, p.lean - 0.1f, p.lean + 0.25f);
    }
    p.hipHeight = LegReach(p);
    return p;
}

HeroPose Blend(const HeroPose& a, const HeroPose& b, f32 t) {
    HeroPose p;
    for (size_t i = 0; i < 2; ++i) {
        p.legs[i] = {Mix(a.legs[i].swing, b.legs[i].swing, t), Mix(a.legs[i].knee, b.legs[i].knee, t), Mix(a.legs[i].out, b.legs[i].out, t)};
        p.arms[i] = {Mix(a.arms[i].swing, b.arms[i].swing, t), Mix(a.arms[i].elbow, b.arms[i].elbow, t), Mix(a.arms[i].out, b.arms[i].out, t)};
    }
    p.lean = Mix(a.lean, b.lean, t);
    p.twist = Mix(a.twist, b.twist, t);
    p.headPitch = Mix(a.headPitch, b.headPitch, t);
    p.headYaw = Mix(a.headYaw, b.headYaw, t);
    p.grip = Mix(a.grip, b.grip, t);
    p.belt = Mix(a.belt, b.belt, t);
    p.hipYaw = Mix(a.hipYaw, b.hipYaw, t);
    p.aim = Mix(a.aim, b.aim, t);
    p.aimPitch = Mix(a.aimPitch, b.aimPitch, t);
    p.aimYaw = Mix(a.aimYaw, b.aimYaw, t);
    p.recoil = Mix(a.recoil, b.recoil, t);
    p.reach = Mix(a.reach, b.reach, t);
    p.hipHeight = LegReach(p);
    return p;
}

ObjectTransform HeroRig::PlaceLauncher(const XMFLOAT3& hips, const XMFLOAT4& orientation, const HeroPose& pose) {
    const XMVECTOR body = XMLoadFloat4(&orientation);
    const XMVECTOR root = XMLoadFloat3(&hips);
    const XMVECTOR torso = TorsoTurn(pose, body);
    // On the back: upright and slanting, the grips to the side, the scope away from the body.
    const XMVECTOR onBack = XMQuaternionMultiply(
        XMQuaternionMultiply(XMQuaternionMultiply(TurnZ(-XM_PIDIV2), TurnX(-XM_PIDIV2)), TurnZ(0.5f)), torso);
    const XMVECTOR backCorner = Along(Along(root, 0, 15.0f, -8.6f, torso), -12.0f, -14.0f, -20.0f, onBack);
    // On the shoulder, pointing where the character looks.
    const XMVECTOR aimed = XMQuaternionMultiply(XMQuaternionMultiply(TurnX(-pose.aimPitch), TurnY(pose.aimYaw)), body);
    const XMVECTOR shoulder = Along(Along(root, kShoulderOut, kShoulder, 0, torso), 1.0f, 3.0f, 0, body);
    const XMVECTOR shoulderCorner = Along(shoulder, -launcher::kRest.x, -launcher::kRest.y, -launcher::kRest.z - pose.recoil, aimed);

    ObjectTransform t;
    XMFLOAT3 corner;
    XMStoreFloat3(&corner, XMVectorLerp(backCorner, shoulderCorner, Smooth(pose.aim)));
    t.position = {corner.x, corner.y, corner.z};
    XMStoreFloat4(&t.rotation, XMQuaternionNormalize(XMQuaternionSlerp(onBack, aimed, Smooth(pose.aim))));
    return t;
}

std::array<ObjectTransform, HeroRig::kParts> HeroRig::Place(const XMFLOAT3& hips, const XMFLOAT4& orientation, const HeroPose& pose) {
    std::array<ObjectTransform, kParts> out;
    const auto put = [&](Part part, FXMVECTOR joint, FXMVECTOR rotation) {
        XMFLOAT3 corner;
        XMStoreFloat3(&corner, Along(joint, -kCell * 0.5f, -kInfo[part].joint, -12.0f, rotation));
        out[part].position = {corner.x, corner.y, corner.z};
        XMStoreFloat4(&out[part].rotation, XMQuaternionNormalize(rotation));
        out[part].colorOrigin = {kInfo[part].cell * kCell, 0, 0};
    };

    const XMVECTOR body = XMLoadFloat4(&orientation);
    const XMVECTOR root = XMLoadFloat3(&hips);
    const XMVECTOR torso = TorsoTurn(pose, body);
    put(Torso, root, torso);
    // The head keeps looking ahead whatever the shoulders do.
    const XMVECTOR head = XMQuaternionMultiply(XMQuaternionMultiply(TurnX(-pose.headPitch), TurnY(pose.headYaw - pose.twist)), torso);
    put(Head, Along(root, 0, kNeck, 0, torso), head);
    const XMVECTOR legs = XMQuaternionMultiply(TurnY(pose.hipYaw), body);
    std::array<XMFLOAT3, 2> grips{}; // left, right
    if (pose.aim > 0.01f) {
        const ObjectTransform held = PlaceLauncher(hips, orientation, pose);
        const auto mix = [&](f32 a, f32 b) { return Mix(a, b, pose.reach); };
        grips[0] = PointOn(held, {mix(launcher::kFrontGrip.x, 11.0f), mix(launcher::kFrontGrip.y, 9.5f), mix(launcher::kFrontGrip.z, 44.0f)});
        grips[1] = PointOn(held, launcher::kTrigger);
    }
    for (size_t i = 0; i < 2; ++i) {
        const f32 side = i == 0 ? -1.0f : 1.0f;
        const HeroPose::Leg& leg = pose.legs[i];
        const XMVECTOR hip = Along(root, side * kHipOut, 0, 0, legs);
        const XMVECTOR thigh = XMQuaternionMultiply(XMQuaternionMultiply(TurnX(-leg.swing), TurnZ(side * leg.out)), legs);
        put(static_cast<Part>(ThighL + i), hip, thigh);
        put(static_cast<Part>(ShinL + i), Along(hip, 0, -kThigh, 0, thigh), XMQuaternionMultiply(TurnX(leg.knee), thigh));

        const HeroPose::Arm& arm = pose.arms[i];
        const XMVECTOR shoulder = Along(root, side * kShoulderOut, kShoulder, 0, torso);
        XMVECTOR upper = XMQuaternionMultiply(XMQuaternionMultiply(TurnX(-arm.swing), TurnZ(side * arm.out)), torso);
        XMVECTOR fore = XMQuaternionMultiply(TurnX(-arm.elbow), upper);
        if (pose.aim > 0.01f) {
            const ArmTurns held = Reach(shoulder, XMLoadFloat3(&grips[i]), XMVector3Rotate(XMVectorSet(side * 0.45f, -1.0f, -0.1f, 0), body));
            upper = XMQuaternionSlerp(upper, held.upper, Smooth(pose.aim));
            fore = XMQuaternionSlerp(fore, held.fore, Smooth(pose.aim));
        }
        const XMVECTOR elbow = Along(shoulder, 0, -kUpperArm, 0, upper);
        put(static_cast<Part>(UpperArmL + i), shoulder, upper);
        put(static_cast<Part>(ForearmL + i), elbow, fore);
        if (i == 1) { // across the palm: the handle points forward when the arm hangs down
            const XMVECTOR inHand = XMQuaternionMultiply(XMQuaternionMultiply(TurnX(XM_PIDIV2 * 0.85f), TurnY(pose.grip)), fore);
            // On the belt at the left hip, the handle down.
            const XMVECTOR onBelt = XMQuaternionMultiply(TurnX(0.12f), torso);
            put(Hammer, XMVectorLerp(Along(elbow, 0, -kForearm, 0, fore), Along(root, -8.6f, -7.0f, 0.5f, torso), Smooth(pose.belt)),
                XMQuaternionSlerp(inHand, onBelt, Smooth(pose.belt)));
        }
    }
    return out;
}

Result<std::unique_ptr<HeroRig>> HeroRig::Create(const std::filesystem::path& path, voxel::MaterialRegistry& materials,
                                                  Renderer& renderer, RenderObjectId firstId) {
    auto model = interop::LoadModel(path);
    if (!model) {
        return std::unexpected(model.error());
    }
    if (model->size[0] != 7 * kCell || model->size[2] != kCell) {
        return MakeError("{}: a character needs 7 parts in cells of 24 x 24 voxels (see Models/hero.rhai)", path.string());
    }
    const auto ids = voxel::RegisterModelPalette(materials, *model);
    if (!ids) {
        return std::unexpected(ids.error());
    }
    std::unique_ptr<HeroRig> rig(new HeroRig(renderer, firstId));
    for (size_t part = 0; part < kParts; ++part) {
        const voxel::DetachedCluster grid = voxel::CutFromModel(*model, *ids, {kInfo[part].cell * kCell, 0, 0},
                                                                {(kInfo[part].cell + 1) * kCell, static_cast<i32>(model->size[1]), kCell});
        for (auto& [coord, mesh] : MeshGrid(grid)) {
            renderer.UploadObjectMesh(firstId + part, coord, std::move(mesh));
        }
    }
    rig->Hide();
    return rig;
}

HeroRig::~HeroRig() {
    for (size_t part = 0; part < kParts; ++part) {
        m_renderer.RemoveObject(m_firstId + part);
    }
}

void HeroRig::Show(const XMFLOAT3& hips, const XMFLOAT4& orientation, const HeroPose& pose) {
    const auto parts = Place(hips, orientation, pose);
    for (size_t part = 0; part < kParts; ++part) {
        m_renderer.SetObjectTransform(m_firstId + part, parts[part]);
    }
}

void HeroRig::Hide() {
    for (size_t part = 0; part < kParts; ++part) {
        m_renderer.SetObjectTransform(m_firstId + part, ObjectTransform{{0.0, -1000.0, 0.0}, {0, 0, 0, 1}, {}});
    }
}

} // namespace nova
