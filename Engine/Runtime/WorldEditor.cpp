#include "Runtime/WorldEditor.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <random>

#include "Editor/Editor.h"
#include "Renderer/Renderer.h"
#include "Voxel/Connectivity.h"
#include "Voxel/VoxelConstants.h"
#include "Voxel/VoxelWorld.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr RenderObjectId kGhostObject = RenderObjectId{1} << 44; // 40 to 43: character, launcher, car wheels, other players
constexpr f64 kReach = 6000.0;                  // voxels: 150 m
constexpr size_t kLargestGhost = 14'000'000;    // voxels; what is larger only shows its box
constexpr size_t kLiveChunks = 1500;            // larger things follow a slider when it is let go
constexpr f64 kLiveSeconds = 0.12;
constexpr f32 kSize = voxel::kDefaultVoxelSize;
constexpr f32 kRoadHeight = 0.9f; // of the surface over what the road lies on, meters

constexpr u32 kWhite = EditorColor(255, 255, 255);
constexpr u32 kYellow = EditorColor(255, 214, 70);
constexpr u32 kGreen = EditorColor(110, 255, 130);
constexpr u32 kBlue = EditorColor(110, 190, 255, 220);

XMFLOAT3 Meters(const std::array<f64, 3>& voxels) {
    return {static_cast<f32>(voxels[0]) * kSize, static_cast<f32>(voxels[1]) * kSize, static_cast<f32>(voxels[2]) * kSize};
}
std::array<f64, 3> Voxels(const ObjectSpec::Point& p) {
    return {static_cast<f64>(p[0]) / static_cast<f64>(kSize), static_cast<f64>(p[1]) / static_cast<f64>(kSize), static_cast<f64>(p[2]) / static_cast<f64>(kSize)};
}

ObjectId NewId() { // unique without asking the other players
    static std::mt19937_64 random{std::random_device{}() ^ (u64{std::random_device{}()} << 32)};
    return (random() >> 12) | (u64{1} << 48);
}

// How far from the ray a point is, and how far along it (voxels).
std::pair<f64, f64> FromRay(const WorldPointer& ray, const std::array<f64, 3>& p) {
    const std::array<f64, 3> d{p[0] - ray.origin[0], p[1] - ray.origin[1], p[2] - ray.origin[2]};
    const f64 along = d[0] * ray.direction[0] + d[1] * ray.direction[1] + d[2] * ray.direction[2];
    const f64 square = d[0] * d[0] + d[1] * d[1] + d[2] * d[2] - along * along;
    return {std::sqrt(std::max(square, 0.0)), along};
}

} // namespace

WorldEditor::WorldEditor(WorldObjects& objects, ObjectLibrary& library, const voxel::VoxelWorld& world, Renderer* renderer, Ground ground, Change change)
    : m_objects(objects), m_library(library), m_world(world), m_renderer(renderer), m_ground(std::move(ground)), m_change(std::move(change)) {}

WorldEditor::~WorldEditor() { DropGhost(); }

void WorldEditor::SetOpen(bool open) {
    m_open = open;
    if (!open) {
        while (Cancel()) {
        }
        m_message.clear();
    }
}

bool WorldEditor::Cancel() {
    if (m_drawing) {
        m_drawing.reset();
        m_nextPoint.reset();
        return true;
    }
    if (m_held) {
        m_held.reset();
        DropGhost();
        return true;
    }
    if (m_selected != 0) {
        Select(0);
        return true;
    }
    return false;
}

const ObjectSpec* WorldEditor::SelectedSpec() const {
    const WorldObjects::Object* o = m_selected != 0 ? m_objects.Find(m_selected) : nullptr;
    return o ? &o->spec : nullptr;
}

void WorldEditor::Select(ObjectId id) {
    m_selected = id;
    m_point.reset();
    m_dragging = m_dirty = m_editing = m_joinSteps = false;
    if (const ObjectSpec* spec = SelectedSpec()) {
        m_draft = *spec;
    } else {
        m_selected = 0;
    }
}

void WorldEditor::Commit(ObjectId id, std::optional<ObjectSpec> after, bool joinLast) {
    const WorldObjects::Object* now = m_objects.Find(id);
    if (joinLast && !m_done.empty() && m_done.back().id == id) {
        m_done.back().after = after;
    } else {
        m_done.push_back({id, now ? std::optional(now->spec) : std::nullopt, after});
        if (m_done.size() > 200) {
            m_done.erase(m_done.begin());
        }
    }
    m_undone.clear();
    m_message.clear();
    m_sinceCommit = 0.0;
    m_change(id, after);
}

ObjectId WorldEditor::Add(const ObjectSpec& spec) {
    const ObjectId id = NewId();
    Commit(id, spec);
    return id;
}

bool WorldEditor::Remove(ObjectId id) {
    if (!m_objects.Find(id)) {
        return false;
    }
    if (m_selected == id) {
        Select(0);
    }
    Commit(id, std::nullopt);
    return true;
}

bool WorldEditor::Undo() {
    if (m_done.empty()) {
        return false;
    }
    const Step step = m_done.back();
    m_done.pop_back();
    m_undone.push_back(step);
    m_dirty = false;
    m_change(step.id, step.before);
    return true;
}

bool WorldEditor::Redo() {
    if (m_undone.empty()) {
        return false;
    }
    const Step step = m_undone.back();
    m_undone.pop_back();
    m_done.push_back(step);
    m_dirty = false;
    m_change(step.id, step.after);
    return true;
}

void WorldEditor::Finished(const WorldObjects::Finished& done) {
    if (!done.problem.empty()) {
        m_message = "Not built: " + done.problem;
        if (!m_done.empty() && m_done.back().id == done.id) {
            m_done.pop_back();
        }
        if (done.id == m_selected) {
            m_dirty = false;
        }
    }
    if (done.id == m_selected && !m_dirty && !m_editing) {
        if (const ObjectSpec* spec = SelectedSpec()) {
            m_draft = *spec;
        } else {
            Select(0);
        }
    }
}

std::array<u32, 3> WorldEditor::SizeOf(const ObjectSpec& spec) const {
    if (spec.kind == ObjectSpec::Kind::Relief) {
        return voxel::ReliefSize(spec.relief);
    }
    if (spec.kind == ObjectSpec::Kind::Model) {
        if (const ObjectLibrary::Model* m = m_library.Get(spec.model)) {
            return m->model->size;
        }
    }
    return {};
}

f32 WorldEditor::Snapped(f32 v) const {
    return m_snap >= kSize ? std::round(v / m_snap) * m_snap : v;
}

std::optional<voxel::RayHit> WorldEditor::Hit(const WorldPointer& pointer) const {
    auto hit = voxel::RaycastVoxels(m_world, pointer.origin, pointer.direction, kReach);
    if (hit || pointer.direction[1] > -0.01) {
        return hit;
    }
    // Nothing there: the river bed far out was never needed, so it was never made.
    voxel::RayHit bed;
    const f64 floor = m_ground(pointer.origin[0], pointer.origin[2]);
    f64 t = (floor - pointer.origin[1]) / pointer.direction[1];
    for (int i = 0; i < 3 && t > 0.0; ++i) {
        t = (m_ground(pointer.origin[0] + pointer.direction[0] * t, pointer.origin[2] + pointer.direction[2] * t) - pointer.origin[1]) / pointer.direction[1];
    }
    if (t <= 0.0 || t > kReach) {
        return std::nullopt;
    }
    bed.distance = t;
    bed.normal = {0, 1, 0};
    bed.point = {pointer.origin[0] + pointer.direction[0] * t, pointer.origin[1] + pointer.direction[1] * t, pointer.origin[2] + pointer.direction[2] * t};
    return bed;
}

std::optional<ObjectSpec::Point> WorldEditor::PlaceAt(const WorldPointer& pointer, const ObjectSpec& spec) const {
    const auto hit = Hit(pointer);
    if (!hit) {
        return std::nullopt;
    }
    const std::array<u32, 3> size = SizeOf(spec);
    std::array<f64, 3> at = hit->point;
    if (hit->normal[1] == 0) { // against a wall: beside it
        f64 reach = 0.0;
        for (const auto& c : voxel::ShapeCorners({{}, spec.degrees}, size)) {
            reach = std::max(reach, -(c[0] * hit->normal[0] + c[2] * hit->normal[2]));
        }
        at[0] += hit->normal[0] * reach;
        at[2] += hit->normal[2] * reach;
    }
    at[1] += voxel::ShapeSink(spec.degrees, size);
    const XMFLOAT3 m = Meters(at);
    return ObjectSpec::Point{Snapped(m.x), m.y, Snapped(m.z)};
}

void WorldEditor::Hold(const ObjectSpec& spec) {
    Cancel();
    Select(0);
    m_drawing.reset();
    m_held = Held{.spec = spec};
    m_message.clear();
}

void WorldEditor::DrawRoad() {
    Cancel();
    Select(0);
    m_held.reset();
    DropGhost();
    m_drawing.emplace();
    m_message.clear();
}

void WorldEditor::Update(f64 deltaSeconds, const WorldPointer& pointer, const WorldEditorKeys& keys) {
    m_sinceCommit += deltaSeconds;
    if (m_open) {
        if (keys.undo) {
            Undo();
        }
        if (keys.redo) {
            Redo();
        }
        if (m_held) {
            UpdateHeld(pointer, keys);
        } else if (m_drawing) {
            UpdateRoadDrawing(pointer, keys);
        } else {
            if (m_selected != 0 && !SelectedSpec()) {
                Select(0); // someone removed it
            }
            const bool road = m_selected != 0 && m_draft.kind == ObjectSpec::Kind::Road;
            if (road) {
                UpdateRoadHandles(pointer, keys);
            }
            if (m_selected != 0) {
                if (keys.remove && !m_point) {
                    Remove(m_selected);
                } else if (keys.move && !road) {
                    m_held = Held{.spec = m_draft, .moving = m_selected};
                } else if (keys.duplicate && !road) {
                    const ObjectSpec copy = m_draft;
                    Hold(copy);
                } else if ((keys.raise || keys.lower) && !road) {
                    m_draft.position[1] += (keys.raise ? 1.0f : -1.0f) * (pointer.shift ? 0.5f : 0.1f);
                    m_dirty = true;
                }
            }
            if (pointer.pressed && pointer.free && !m_dragging) {
                const auto hit = voxel::RaycastVoxels(m_world, pointer.origin, pointer.direction, kReach);
                const WorldObjects::Object* o = hit ? m_objects.At(hit->voxel, hit->value.material) : nullptr;
                if (const ObjectId id = o ? o->id : 0; id != m_selected) {
                    Select(id);
                }
            }
        }
    }
    // The world follows what was changed in the panel: small things at once, large ones when let go of.
    if (m_dirty && m_selected != 0 && !m_objects.IsBusyWith(m_selected)) {
        const WorldObjects::Object* o = m_objects.Find(m_selected);
        const bool live = o && o->shape->Chunks().size() <= kLiveChunks && m_draft.kind != ObjectSpec::Kind::Road;
        if (!o || o->spec == m_draft) {
            m_dirty = false;
        } else if (!m_editing || (live && m_sinceCommit > kLiveSeconds)) {
            m_dirty = false;
            Commit(m_selected, m_draft, m_joinSteps);
            m_joinSteps = m_editing;
        }
    }
    if (!m_editing) {
        m_joinSteps = false;
    }
    UpdateGhost();
}

void WorldEditor::UpdateHeld(const WorldPointer& pointer, const WorldEditorKeys& keys) {
    Held& held = *m_held;
    if (pointer.free && pointer.wheel != 0.0f) {
        f32& angle = held.spec.degrees[pointer.shift ? 1 : pointer.ctrl ? 2 : 0];
        angle = std::remainder(angle + pointer.wheel * m_turnStep, 360.0f);
    }
    if (keys.raise || keys.lower) {
        held.lift += (keys.raise ? 1.0f : -1.0f) * (pointer.shift ? 0.5f : 0.1f);
    }
    if (pointer.free) {
        if (const auto at = PlaceAt(pointer, held.spec)) {
            held.spec.position = {(*at)[0], (*at)[1] + held.lift, (*at)[2]};
            held.placed = true;
        }
    }
    if (pointer.pressed && pointer.free && held.placed) {
        if (held.moving != 0) {
            const ObjectId id = held.moving;
            Commit(id, held.spec);
            m_held.reset();
            DropGhost();
            m_selected = id;
            m_draft = m_done.back().after.value_or(m_draft);
        } else {
            Add(held.spec); // and another one, until Esc
        }
    } else if (keys.remove) {
        Cancel();
    }
}

void WorldEditor::UpdateRoadDrawing(const WorldPointer& pointer, const WorldEditorKeys& keys) {
    if (pointer.free) {
        const auto hit = Hit(pointer);
        m_nextPoint.reset();
        if (hit) {
            const XMFLOAT3 m = Meters(hit->point);
            // The road goes on at the height it has, unless the ground is higher.
            const f32 height = m.y + kRoadHeight;
            m_nextPoint = {Snapped(m.x), m_drawing->empty() ? height : std::max(height, m_drawing->back()[1]), Snapped(m.z)};
        }
        if (pointer.pressed && m_nextPoint && m_drawing->size() < ObjectSpec::kMaxRoadPoints) {
            m_drawing->push_back(*m_nextPoint);
        }
    }
    if ((keys.raise || keys.lower) && !m_drawing->empty()) {
        m_drawing->back()[1] += keys.raise ? 0.25f : -0.25f;
    }
    if (keys.remove && !m_drawing->empty()) {
        m_drawing->pop_back();
    }
    if (keys.finish) {
        BuildDrawnRoad();
    }
}

void WorldEditor::BuildDrawnRoad() {
    if (!m_drawing) {
        return;
    }
    if (m_drawing->size() < 2) {
        m_message = "A road needs two points at least";
        return;
    }
    ObjectSpec road;
    road.kind = ObjectSpec::Kind::Road;
    road.points = std::move(*m_drawing);
    m_drawing.reset();
    m_nextPoint.reset();
    Add(road);
}

void WorldEditor::UpdateRoadHandles(const WorldPointer& pointer, const WorldEditorKeys& keys) {
    std::vector<ObjectSpec::Point>& points = m_draft.points;
    if (m_point && *m_point >= points.size()) {
        m_point.reset();
    }
    if (pointer.pressed && pointer.free) {
        // Whole points first, then the small ones between them.
        std::optional<size_t> nearest, between;
        f64 best = 1e30;
        const auto look = [&](const std::array<f64, 3>& p, size_t i, std::optional<size_t>& to) {
            const auto [away, along] = FromRay(pointer, p);
            if (along > 0.0 && away < along * 0.018 + 4.0 && away / along < best) {
                best = away / along;
                to = i;
            }
        };
        for (size_t i = 0; i < points.size(); ++i) {
            look(Voxels(points[i]), i, nearest);
        }
        if (!nearest && points.size() < ObjectSpec::kMaxRoadPoints) {
            for (size_t i = 0; i + 1 < points.size(); ++i) {
                const auto a = Voxels(points[i]), b = Voxels(points[i + 1]);
                look({(a[0] + b[0]) / 2, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2}, i, between);
            }
        }
        if (between) {
            const ObjectSpec::Point &a = points[*between], &b = points[*between + 1];
            const ObjectSpec::Point middle{(a[0] + b[0]) / 2, (a[1] + b[1]) / 2, (a[2] + b[2]) / 2};
            points.insert(points.begin() + static_cast<std::ptrdiff_t>(*between) + 1, middle);
            nearest = *between + 1;
        }
        if (nearest) {
            m_point = nearest;
            m_dragging = m_editing = true;
        }
    }
    if (m_dragging && m_point) {
        ObjectSpec::Point& p = points[*m_point];
        const auto at = Voxels(p);
        if (pointer.shift) { // up and down, on an upright plane that faces the camera
            const f64 flat = pointer.direction[0] * pointer.direction[0] + pointer.direction[2] * pointer.direction[2];
            if (flat > 1e-4) {
                const f64 t = ((at[0] - pointer.origin[0]) * pointer.direction[0] + (at[2] - pointer.origin[2]) * pointer.direction[2]) / flat;
                if (t > 0.0 && t < kReach) {
                    p[1] = static_cast<f32>(pointer.origin[1] + pointer.direction[1] * t) * kSize;
                    m_dirty = true;
                }
            }
        } else if (std::abs(pointer.direction[1]) > 0.01) { // along its own height
            const f64 t = (at[1] - pointer.origin[1]) / pointer.direction[1];
            if (t > 0.0 && t < kReach) {
                p[0] = Snapped(static_cast<f32>(pointer.origin[0] + pointer.direction[0] * t) * kSize);
                p[2] = Snapped(static_cast<f32>(pointer.origin[2] + pointer.direction[2] * t) * kSize);
                m_dirty = true;
            }
        }
        if (pointer.released || !pointer.down) {
            m_dragging = m_editing = false;
        }
        return;
    }
    if (m_point && (keys.raise || keys.lower)) {
        points[*m_point][1] += (keys.raise ? 1.0f : -1.0f) * (pointer.shift ? 1.0f : 0.25f);
        m_dirty = true;
    }
    if (m_point && keys.remove && points.size() > 2) {
        points.erase(points.begin() + static_cast<std::ptrdiff_t>(*m_point));
        m_point.reset();
        m_dirty = true;
    }
}

// ---- What follows the pointer

void WorldEditor::DropGhost() {
    if (m_renderer && m_ghost.shown) {
        m_renderer->RemoveObject(kGhostObject);
    }
    m_ghost.shown = false;
    m_ghost.model.clear(); // meshes still being made are thrown away when they are done
}

void WorldEditor::UpdateGhost() {
    if (!m_renderer) {
        return;
    }
    const bool wanted = m_held && m_held->spec.kind == ObjectSpec::Kind::Model;
    if (!wanted) {
        if (m_ghost.shown) {
            DropGhost();
        }
        return;
    }
    const ObjectSpec& spec = m_held->spec;
    const bool idle = !m_ghost.meshing.valid();
    if (m_ghost.model != spec.model) {
        if (m_ghost.shown) {
            DropGhost();
        }
        if (!idle && m_ghost.meshing.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return; // of another model; its end is waited for
        }
        m_ghost.meshing = {};
        const ObjectLibrary::Model* m = m_library.Get(spec.model);
        if (!m) {
            if (const std::string problem = m_library.Problem(spec.model); !problem.empty()) {
                m_message = problem;
                m_held.reset();
            }
            return;
        }
        m_ghost.model = spec.model;
        if (m->model->voxels.size() <= kLargestGhost) {
            m_ghost.meshing = std::async(std::launch::async, [model = m->model, ids = m->ids] {
                const auto& s = model->size;
                return MeshGrid(voxel::CutFromModel(*model, ids, {0, 0, 0}, {static_cast<i32>(s[0]), static_cast<i32>(s[1]), static_cast<i32>(s[2])}));
            });
        }
        return;
    }
    if (m_ghost.meshing.valid() && m_ghost.meshing.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        for (auto& [chunk, mesh] : m_ghost.meshing.get()) {
            m_renderer->UploadObjectMesh(kGhostObject, chunk, std::move(mesh));
        }
        m_ghost.shown = true;
    }
    if (m_ghost.shown) {
        const std::array<u32, 3> size = SizeOf(spec);
        const voxel::ShapePose pose = spec.Pose();
        const voxel::ShapeRotation r = voxel::ShapeRotation::From(pose.degrees);
        const auto corner = r.Turn({static_cast<f64>(size[0]) * -0.5, 0.0, static_cast<f64>(size[2]) * -0.5});
        ObjectTransform t;
        for (size_t i = 0; i < 3; ++i) {
            t.position[i] = (pose.position[i] + corner[i]) * static_cast<f64>(kSize) + (m_held->placed ? 0.0 : -1000.0);
        }
        XMStoreFloat4(&t.rotation, XMQuaternionRotationRollPitchYaw(XMConvertToRadians(spec.degrees[1]), XMConvertToRadians(spec.degrees[0]),
                                                                    XMConvertToRadians(spec.degrees[2])));
        m_renderer->SetObjectTransform(kGhostObject, t);
    }
}

// ---- The panel

void WorldEditor::OutlineBox(const ObjectSpec& spec, u32 color, EditorFrame& frame) const {
    const std::array<u32, 3> size = SizeOf(spec);
    if (size[0] == 0) {
        return;
    }
    static constexpr int kEdges[12][2] = {{0, 1}, {1, 3}, {3, 2}, {2, 0}, {4, 5}, {5, 7}, {7, 6}, {6, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
    const auto corners = voxel::ShapeCorners(spec.Pose(), size);
    for (const auto& e : kEdges) {
        frame.lines.push_back({Meters(corners[static_cast<size_t>(e[0])]), Meters(corners[static_cast<size_t>(e[1])]), color, 1.8f});
    }
}

void WorldEditor::OutlineRoad(const std::vector<ObjectSpec::Point>& points, u32 color, EditorFrame& frame) const {
    std::vector<std::array<f64, 3>> given;
    for (const ObjectSpec::Point& p : points) {
        given.push_back(Voxels(p));
    }
    const auto line = voxel::LayRoad(given, 40.0);
    constexpr f64 kHalf = 200.0; // of its width
    for (size_t i = 0; i + 1 < line.size(); ++i) {
        for (const f64 side : {-kHalf, 0.0, kHalf}) {
            const auto at = [&](const voxel::RoadStation& s) {
                return Meters({s.at[0] + s.ahead[1] * side, s.at[1] + 6.0, s.at[2] - s.ahead[0] * side});
            };
            frame.lines.push_back({at(line[i]), at(line[i + 1]), color, side == 0.0 ? 2.5f : 1.5f});
        }
    }
}

void WorldEditor::Describe(BuildPanel& panel, EditorFrame& frame) {
    panel.models = &m_library.Names();
    panel.objects = m_objects.All().size();
    panel.busy = m_objects.IsBusy();
    panel.message = m_message;
    panel.snap = &m_snap;
    panel.turnStep = &m_turnStep;
    panel.canUndo = !m_done.empty();
    panel.canRedo = !m_undone.empty();
    panel.drawingRoad = m_drawing.has_value();
    if (m_held) {
        panel.holding = m_held->spec.kind == ObjectSpec::Kind::Model ? m_held->spec.model : m_held->spec.Title();
        if (m_held->placed) {
            OutlineBox(m_held->spec, kGreen, frame);
        }
    }
    if (m_drawing) {
        std::vector<ObjectSpec::Point> points = *m_drawing;
        for (const ObjectSpec::Point& p : points) {
            frame.marks.push_back({{p[0], p[1], p[2]}, 7.0f, kYellow, {}});
        }
        if (m_nextPoint) {
            points.push_back(*m_nextPoint);
            frame.marks.push_back({{(*m_nextPoint)[0], (*m_nextPoint)[1], (*m_nextPoint)[2]}, 5.0f, kGreen, {}});
        }
        OutlineRoad(points, kGreen, frame);
    }
    if (m_selected != 0 && !m_held && SelectedSpec()) {
        panel.selected = m_draft.Title();
        if (m_draft.kind == ObjectSpec::Kind::Road) {
            panel.piers = &m_draft.piers;
            panel.lamps = &m_draft.lamps;
            panel.roadPoints = m_draft.points.size();
            panel.roadPoint = m_point ? &m_draft.points[*m_point] : nullptr;
            OutlineRoad(m_draft.points, m_dirty || m_objects.IsBusyWith(m_selected) ? kGreen : kBlue, frame);
            for (size_t i = 0; i < m_draft.points.size(); ++i) {
                const ObjectSpec::Point& p = m_draft.points[i];
                frame.marks.push_back({{p[0], p[1] + 0.15f, p[2]}, m_point == i ? 10.0f : 8.0f, m_point == i ? kYellow : kWhite, {}});
                if (i + 1 < m_draft.points.size()) {
                    const ObjectSpec::Point& q = m_draft.points[i + 1];
                    frame.marks.push_back({{(p[0] + q[0]) / 2, (p[1] + q[1]) / 2 + 0.15f, (p[2] + q[2]) / 2}, 4.5f, kBlue, {}});
                }
            }
        } else {
            panel.position = &m_draft.position;
            panel.degrees = &m_draft.degrees;
            panel.relief = m_draft.kind == ObjectSpec::Kind::Relief ? &m_draft.relief : nullptr;
            OutlineBox(m_draft, kYellow, frame);
        }
    }
}

void WorldEditor::Apply(const BuildPanel& panel) {
    if (panel.close) {
        SetOpen(false);
        return;
    }
    if (panel.selected.empty()) {
        m_editing = m_dragging;
    } else {
        m_editing = panel.editing || m_dragging;
        m_draft.relief = voxel::Clamped(m_draft.relief);
        const ObjectSpec* now = SelectedSpec();
        if (now && !(*now == m_draft) && !m_objects.IsBusyWith(m_selected)) {
            m_dirty = true;
        }
    }
    if (panel.undo) {
        Undo();
    }
    if (panel.redo) {
        Redo();
    }
    if (panel.take) {
        ObjectSpec spec;
        spec.model = *panel.take;
        Hold(spec);
    } else if (panel.takeRelief) {
        ObjectSpec spec;
        spec.kind = ObjectSpec::Kind::Relief;
        Hold(spec);
    } else if (panel.takeRoad) {
        DrawRoad();
    } else if (panel.finishRoad) {
        BuildDrawnRoad();
    } else if (panel.remove) {
        Remove(m_selected);
    } else if (panel.removePoint && m_point && m_draft.points.size() > 2) {
        m_draft.points.erase(m_draft.points.begin() + static_cast<std::ptrdiff_t>(*m_point));
        m_point.reset();
        m_dirty = true;
    } else if (panel.move && m_selected != 0) {
        m_held = Held{.spec = m_draft, .moving = m_selected};
    } else if (panel.duplicate && m_selected != 0) {
        if (m_draft.kind == ObjectSpec::Kind::Road) {
            ObjectSpec copy = m_draft;
            for (ObjectSpec::Point& p : copy.points) { // beside the first one
                p[0] += 12.0f;
            }
            Add(copy);
        } else {
            const ObjectSpec copy = m_draft;
            Hold(copy);
        }
    } else if (panel.deselect) {
        Select(0);
    }
}

} // namespace nova
