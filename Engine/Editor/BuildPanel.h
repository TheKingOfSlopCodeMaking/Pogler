#pragma once

#include <DirectXMath.h>

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "Core/Types.h"
#include "Voxel/WorldShape.h"

namespace nova {

// Things drawn over the picture at places in the world (meters).
struct WorldLine {
    DirectX::XMFLOAT3 from{}, to{};
    u32 color = 0xFFFFFFFF; // ABGR (ImGui)
    f32 thickness = 1.5f;
};
struct WorldMark { // a round handle, or a name over someone's head
    DirectX::XMFLOAT3 at{};
    f32 radius = 0.0f; // pixels; 0 = only the text
    u32 color = 0xFFFFFFFF;
    std::string text;
};

// The panel of the in-game editor (-editor): the objects there are, the selected one's settings, and what
// was pressed. The runtime (WorldEditor) fills it every frame and carries out what was pressed.
struct BuildPanel {
    const std::vector<std::string>* models = nullptr; // names of the library
    std::string holding;                              // what follows the pointer; empty = nothing
    bool drawingRoad = false;
    size_t objects = 0;
    bool busy = false;
    std::string message; // what went wrong last
    f32* snap = nullptr;     // meters, 0 = none
    f32* turnStep = nullptr; // degrees
    bool canUndo = false, canRedo = false;

    // The selected object, edited in place. Null = nothing of this kind is selected.
    std::string selected; // its title
    std::array<f32, 3>* position = nullptr;
    std::array<f32, 3>* degrees = nullptr;
    voxel::ReliefSettings* relief = nullptr;
    bool* piers = nullptr;
    bool* lamps = nullptr;
    std::array<f32, 3>* roadPoint = nullptr; // the selected one
    size_t roadPoints = 0;

    // Pressed.
    std::optional<std::string> take; // a model of the library
    bool takeRelief = false, takeRoad = false, finishRoad = false;
    bool remove = false, removePoint = false, duplicate = false, move = false, deselect = false;
    bool undo = false, redo = false, save = false, close = false;
    bool editing = false; // a slider is being held
};

} // namespace nova
