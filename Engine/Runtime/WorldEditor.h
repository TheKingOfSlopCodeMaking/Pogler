#pragma once

#include <DirectXMath.h>

#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Core/Types.h"
#include "Renderer/ObjectTransform.h"
#include "Runtime/DebrisPiece.h"
#include "Runtime/WorldObjects.h"
#include "Voxel/VoxelRaycast.h"

namespace nova {

class Renderer;
struct BuildPanel;
struct EditorFrame;
namespace voxel {
class VoxelWorld;
}

// Where the pointer is and what it does (voxel space).
struct WorldPointer {
    voxel::VoxelSpacePoint origin{};
    voxel::VoxelSpacePoint direction{}; // unit
    bool free = true;                   // not over a panel
    bool pressed = false, down = false, released = false;
    bool shift = false, ctrl = false;
    f32 wheel = 0.0f;
};
struct WorldEditorKeys { // pressed this frame
    bool raise = false, lower = false, remove = false, undo = false, redo = false, duplicate = false, move = false, finish = false;
};

// The in-game editor (-editor): puts objects into the running world, turns and moves them, bends roads.
// What it wants changed goes through one function, so that the others in a shared game get it as well.
class WorldEditor {
public:
    using Change = std::function<void(ObjectId, const std::optional<ObjectSpec>&)>;
    using Ground = std::function<f64(f64 x, f64 z)>; // voxels: where there is nothing else to put things on

    // `renderer` may be null (tests): then nothing follows the pointer visibly.
    WorldEditor(WorldObjects& objects, ObjectLibrary& library, const voxel::VoxelWorld& world, Renderer* renderer, Ground ground, Change change);
    ~WorldEditor();

    void SetOpen(bool open);
    [[nodiscard]] bool IsOpen() const { return m_open; }
    // Lets go of what is held, then of what is selected. False = there was nothing.
    bool Cancel();

    void Update(f64 deltaSeconds, const WorldPointer& pointer, const WorldEditorKeys& keys);
    // The panel, and what is drawn into the picture.
    void Describe(BuildPanel& panel, EditorFrame& frame);
    // Does what was pressed in the panel.
    void Apply(const BuildPanel& panel);
    // Hears how changes went.
    void Finished(const WorldObjects::Finished& done);

    // Something new follows the pointer from now on.
    void Hold(const ObjectSpec& spec);
    void DrawRoad(); // point by point
    // At once, without the pointer. Returns the number it got.
    ObjectId Add(const ObjectSpec& spec);
    bool Remove(ObjectId id);
    bool Undo();
    bool Redo();
    void Select(ObjectId id);
    [[nodiscard]] ObjectId Selected() const { return m_selected; }
    [[nodiscard]] bool Holding() const { return m_held.has_value(); }
    // The place a thing would get where the pointer shows, lifted so that it stands on it.
    [[nodiscard]] std::optional<ObjectSpec::Point> PlaceAt(const WorldPointer& pointer, const ObjectSpec& spec) const;
    [[nodiscard]] std::array<u32, 3> SizeOf(const ObjectSpec& spec) const; // voxels, 0 = not known yet

private:
    struct Step {
        ObjectId id = 0;
        std::optional<ObjectSpec> before, after;
    };
    struct Held {
        ObjectSpec spec;
        ObjectId moving = 0; // 0 = a new one
        f32 lift = 0.0f;     // meters, by hand
        bool placed = false; // the pointer shows somewhere
    };
    struct Ghost {
        std::string model;
        std::future<ObjectMeshes> meshing;
        bool shown = false;
    };
    void Commit(ObjectId id, std::optional<ObjectSpec> after, bool joinLast = false);
    void UpdateHeld(const WorldPointer& pointer, const WorldEditorKeys& keys);
    void UpdateRoadDrawing(const WorldPointer& pointer, const WorldEditorKeys& keys);
    void UpdateRoadHandles(const WorldPointer& pointer, const WorldEditorKeys& keys);
    void UpdateGhost();
    void DropGhost();
    void BuildDrawnRoad();
    [[nodiscard]] const ObjectSpec* SelectedSpec() const;
    [[nodiscard]] std::optional<voxel::RayHit> Hit(const WorldPointer& pointer) const;
    [[nodiscard]] f32 Snapped(f32 v) const;
    void OutlineBox(const ObjectSpec& spec, u32 color, EditorFrame& frame) const;
    void OutlineRoad(const std::vector<ObjectSpec::Point>& points, u32 color, EditorFrame& frame) const;

    WorldObjects& m_objects;
    ObjectLibrary& m_library;
    const voxel::VoxelWorld& m_world;
    Renderer* m_renderer;
    Ground m_ground;
    Change m_change;

    bool m_open = false;
    std::optional<Held> m_held;
    std::optional<std::vector<ObjectSpec::Point>> m_drawing; // a new road
    std::optional<ObjectSpec::Point> m_nextPoint;
    ObjectId m_selected = 0;
    ObjectSpec m_draft;       // the selected object as the panel shows it
    bool m_dirty = false;     // changed there, not yet in the world
    bool m_editing = false;   // a slider or a road point is held
    bool m_joinSteps = false; // the next change belongs to the same drag
    f64 m_sinceCommit = 0.0;
    std::optional<size_t> m_point; // of the selected road
    bool m_dragging = false;
    std::vector<Step> m_done, m_undone;
    std::string m_message;
    f32 m_snap = 0.0f;
    f32 m_turnStep = 15.0f;
    Ghost m_ghost;
};

} // namespace nova
