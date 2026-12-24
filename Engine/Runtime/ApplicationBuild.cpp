// The parts of the application for the chat (T) and the in-game editor (-editor).
#include <SDL3/SDL.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <fstream>
#include <iterator>

#include "Core/Log.h"
#include "Core/Time.h"
#include "Destruction/DestructionSystem.h"
#include "Editor/Editor.h"
#include "Platform/Window.h"
#include "Renderer/Renderer.h"
#include "Runtime/Application.h"
#include "Graphics/DayCycle.h"
#include "Runtime/DebrisSystem.h"
#include "Runtime/Multiplayer.h"
#include "Runtime/Player.h"
#include "Runtime/RemotePlayers.h"
#include "Runtime/Scene.h"
#include "Runtime/WaterSystem.h"
#include "Runtime/WorldSystem.h"
#include "Voxel/VoxelConstants.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr f64 kObjectSeconds = 0.0025;  // of the main thread, per frame
constexpr f64 kLineSeconds = 9.0;       // a line stays on the screen, then fades
constexpr f64 kFadeSeconds = 1.5;
constexpr size_t kShownLines = 60;

u32 ToneColor(Chat::Tone tone) {
    switch (tone) {
    case Chat::Tone::Talk: return EditorColor(255, 255, 255);
    case Chat::Tone::Info: return EditorColor(185, 215, 255);
    case Chat::Tone::Good: return EditorColor(140, 255, 150);
    case Chat::Tone::Error: return EditorColor(255, 140, 115);
    }
    return 0xFFFFFFFFu;
}

} // namespace

void Application::CreateObjects(const std::filesystem::path& models, WorldObjects::Base base, WorldObjects::Ground ground, i32 bottomVoxel) {
    m_library = std::make_unique<ObjectLibrary>(models.lexically_normal(), m_materials);
    m_objects = std::make_unique<WorldObjects>(*m_library, std::move(base), ground, bottomVoxel);
    m_worldEditor = std::make_unique<WorldEditor>(
        *m_objects, *m_library, m_world, m_renderer.get(), [ground](f64 x, f64 z) { return static_cast<f64>(ground(x, z)); },
        [this](ObjectId id, const std::optional<ObjectSpec>& spec) { ChangeObject(id, spec); });
}

Result<void> Application::StartObjects() {
    if (!m_objects) {
        return {};
    }
    m_objects->Start({.voxels = m_world,
                      .jobs = *m_jobs,
                      .isLoaded = [this](voxel::ChunkCoord c) { return m_worldSystem->IsLoaded(c); },
                      .wasGenerated = [this](voxel::ChunkCoord c) { return m_worldSystem->WasGenerated(c); }});
    std::ifstream file(ObjectListPath(), std::ios::binary);
    if (!file) {
        return {};
    }
    const std::string text{std::istreambuf_iterator<char>(file), {}};
    auto list = WorldObjects::ReadList(text);
    if (!list) {
        return MakeError("{}: {}", ObjectListPath().string(), list.error().message);
    }
    NOVA_LOG_INFO("Objects: {} in the saved world", list->size());
    m_objects->Adopt(std::move(*list)); // its voxels are in the saved chunks
    return {};
}

void Application::SaveObjects() {
    if (!m_objects) {
        return;
    }
    std::ofstream file(ObjectListPath(), std::ios::binary | std::ios::trunc);
    file << m_objects->List();
    if (!file.flush()) {
        NOVA_LOG_ERROR("Cannot write {}", ObjectListPath().string());
    }
}

void Application::ChangeObject(ObjectId id, const std::optional<ObjectSpec>& spec) {
    NOVA_LOG_INFO("Object {}: {}", id, spec ? spec->Text() : "removed");
    if (m_net) {
        m_net->SendObject(id, spec);
    }
    m_objects->Change(id, spec);
}

void Application::UpdateObjects(f64 deltaSeconds) {
    m_chat.Update(deltaSeconds);
    if (!m_objects) {
        return;
    }
    if (m_library->Update()) {
        MaterialsChanged();
    }
    if (!m_worldSystem->IsGenerated()) {
        return; // what is still being generated would be written over
    }
    m_objects->Update(kObjectSeconds);
    for (const WorldObjects::Finished& done : m_objects->TakeFinished()) {
        m_worldEditor->Finished(done);
        if (!done.problem.empty()) {
            NOVA_LOG_WARN("Object {} was not built: {}", done.id, done.problem);
            m_chat.Say("Not built: " + done.problem, Chat::Tone::Error);
            continue;
        }
        if (done.voxels == 0) {
            continue;
        }
        NOVA_LOG_INFO("Object {} done: {} voxels changed in {:.2f} s", done.id, done.voxels, done.seconds);
        m_debris->NoteBuilt();
        if (m_scene && m_scene->river) {
            // In the river nothing changes for the water; at its bank it may run in or be kept out.
            const water::RiverBox river = m_scene->RiverVoxels();
            const voxel::VoxelCoord lo{done.min.x, done.min.y, std::max(done.min.z, river.maxZ - 80)};
            if (lo.z < done.max.z && done.max.z > river.maxZ) {
                m_water->NoteWorldChange(lo, {done.max.x, done.max.y, std::min(done.max.z, river.maxZ + 400)});
            }
        }
        if (m_player) {
            m_player->Unstick();
        }
    }
}

// ---- The in-game editor

void Application::ToggleWorldEditor() {
    const bool open = !m_worldEditor->IsOpen();
    m_worldEditor->SetOpen(open);
    NOVA_LOG_INFO("In-game editor {}", open ? "open" : "closed");
}

bool Application::KeyTyped(char letter) const {
    if (letter != 'z' && letter != 'y') {
        return false;
    }
    const bool swapped = SDL_GetKeyFromScancode(SDL_SCANCODE_Z, SDL_KMOD_NONE, false) == SDLK_Y;
    return m_input.WasKeyPressed((letter == 'z') != swapped ? Key::Z : Key::Y);
}

WorldPointer Application::CurrentPointer() const {
    WorldPointer pointer;
    int width = 0, height = 0;
    SDL_GetWindowSize(m_window->SdlHandle(), &width, &height);
    const bool looking = m_window->RelativeMouseMode() || Unattended();
    f32 x = 0.0f, y = 0.0f;
    if (!looking && width > 0 && height > 0) {
        x = m_input.MouseX() / static_cast<f32>(width) * 2.0f - 1.0f;
        y = 1.0f - m_input.MouseY() / static_cast<f32>(height) * 2.0f;
    }
    const XMFLOAT3 p = m_camera.Position(), d = m_camera.RayThrough(x, y);
    constexpr f64 kSize = static_cast<f64>(voxel::kDefaultVoxelSize);
    pointer.origin = {p.x / kSize, p.y / kSize, p.z / kSize};
    pointer.direction = {d.x, d.y, d.z};
    return pointer;
}

void Application::UpdateWorldEditor(f64 deltaSeconds) {
    WorldPointer pointer = CurrentPointer();
    WorldEditorKeys keys;
    const bool typing = m_chat.IsOpen() || m_editor->WantsText();
    pointer.free = !m_editor->WantsMouse() && !m_window->RelativeMouseMode() && !m_chat.IsOpen();
    pointer.pressed = m_input.WasMousePressed(MouseButton::Left);
    pointer.down = m_input.IsMouseDown(MouseButton::Left);
    pointer.released = m_input.WasMouseReleased(MouseButton::Left);
    pointer.wheel = m_input.WheelDelta();
    if (!typing) {
        pointer.shift = m_input.IsKeyDown(Key::LeftShift) || m_input.IsKeyDown(Key::RightShift);
        pointer.ctrl = m_input.IsKeyDown(Key::LeftCtrl) || m_input.IsKeyDown(Key::RightCtrl);
        keys.raise = m_input.WasKeyPressed(Key::R);
        keys.lower = m_input.WasKeyPressed(Key::F);
        keys.remove = m_input.WasKeyPressed(Key::Delete);
        keys.move = m_input.WasKeyPressed(Key::G);
        keys.finish = m_input.WasKeyPressed(Key::Enter);
        keys.undo = pointer.ctrl && KeyTyped('z');
        keys.redo = pointer.ctrl && KeyTyped('y');
        keys.duplicate = pointer.ctrl && m_input.WasKeyPressed(Key::D);
    }
    m_worldEditor->Update(deltaSeconds, pointer, keys);
}

void Application::ShowEditor(EditorFrame& frame) {
    ChatPanel chat;
    chat.open = m_chat.IsOpen();
    chat.history = &m_chat.History();
    chat.commands = m_chatCommands;
    const auto lines = m_chat.Lines();
    for (const Chat::Line& line : lines.last(std::min(lines.size(), kShownLines))) {
        const f64 left = kLineSeconds - (m_chat.Seconds() - line.at);
        chat.lines.push_back({line.text, ToneColor(line.tone), static_cast<f32>(std::clamp(left / kFadeSeconds, 0.0, 1.0))});
    }
    frame.chat = &chat;

    BuildPanel build;
    if (Building()) {
        if (Unattended()) {
            m_worldEditor->Update(0.0, WorldPointer{.free = false}, {}); // its panel is seen, nobody holds the mouse
        }
        m_worldEditor->Describe(build, frame);
        frame.build = &build;
        frame.hint.clear();
    }
    NamePlayers(frame);
    m_editor->Update(frame);

    if (chat.entered) {
        m_chat.Close();
        m_chat.Enter(*chat.entered);
    } else if (chat.close) {
        m_chat.Close();
    }
    if (frame.build && Building()) { // a command may have closed it
        m_worldEditor->Apply(build);
        if (build.save) {
            SaveWorld();
            if (!m_hostsWorld) {
                m_chat.Say("World saved", Chat::Tone::Good);
            }
        }
        if (!Building()) {
            NOVA_LOG_INFO("In-game editor closed");
        }
    }
}

// ---- The chat

void Application::OpenChat() {
    m_chat.Open();
    if (m_window->RelativeMouseMode()) {
        m_window->SetRelativeMouseMode(false);
    }
}

void Application::SetUpChat() {
    using Answer = Chat::Answer;
    using Args = ChatArguments;
    const auto bad = [](std::string text) { return Chat::Bad(std::move(text)); };
    const auto good = [](std::string text) { return Chat::Good(std::move(text)); };

    m_chat.AddCommand("clear", "", "empties the chat", [this](const Args&) {
        m_chat.Clear();
        return Answer{};
    });
    m_chat.AddCommand("time", "HOUR", "time of day, 0 to 24", [this, bad, good](const Args& a) {
        const auto hour = a.Number(0);
        if (!hour || *hour < 0.0f || *hour > 24.0f) {
            return bad("An hour from 0 to 24, please");
        }
        if (m_studio) {
            return bad("A model brings its own light");
        }
        m_editorSettings->hour = WrapHour(*hour);
        return good(std::format("It is {:.0f}:{:02.0f}", std::floor(*hour), std::floor(std::fmod(*hour, 1.0f) * 60.0f)));
    });
    m_chat.AddCommand("shadows", "", "ray-traced shadows or shadow map (F2)", [this, bad](const Args&) {
        if (!m_renderer->RayTracingAvailable()) {
            return bad("This graphics card cannot trace rays");
        }
        m_rayTracedShadows = !m_rayTracedShadows;
        m_editorSettings->rayTracedShadows = m_rayTracedShadows;
        return Answer{m_rayTracedShadows ? "Shadows: ray traced" : "Shadows: shadow map"};
    });
    m_chat.AddCommand("save", "", "saves the world (F5)", [this, good](const Args&) {
        SaveWorld();
        return m_hostsWorld ? Answer{} : good("World saved");
    });
    m_chat.AddCommand("tp", "X Z", "puts your character there (meters)", [this, bad, good](const Args& a) {
        const auto x = a.Number(0), z = a.Number(1);
        if (!m_player) {
            return bad("There is no character here");
        }
        if (!x || !z || a.Count() != 2) {
            return bad("Where to? -tp X Z, for example -tp 65 11");
        }
        if (m_player->Driving()) {
            return bad("Get out first (E)");
        }
        m_player->MoveTo(*x, *z);
        return good(std::format("Now at {:.1f} {:.1f}", *x, *z));
    });
    m_chat.AddCommand("where", "", "where you are (meters)", [this](const Args&) {
        const XMFLOAT3 c = m_camera.Position();
        if (!PlayingHero()) {
            return Answer{std::format("Camera at {:.2f} {:.2f} {:.2f}", c.x, c.y, c.z)};
        }
        const auto& f = m_player->Motion().Feet();
        return Answer{std::format("You are at {:.2f} {:.2f} {:.2f}", f[0] / 40.0, f[1] / 40.0, f[2] / 40.0)};
    });
    m_chat.AddCommand("camera", "X Y Z YAW PITCH", "free camera there; -camera alone goes back to the character", [this, bad](const Args& a) {
        if (a.Count() == 0) {
            m_followHero = true;
            return Answer{};
        }
        std::array<f32, 5> v{};
        for (size_t i = 0; i < v.size(); ++i) {
            const auto n = a.Number(i);
            if (!n) {
                return bad("-camera X Y Z YAW PITCH, in meters and degrees");
            }
            v[i] = *n;
        }
        m_followHero = false;
        m_camera.SetPosition({v[0], v[1], v[2]});
        m_camera.SetYawPitch(XMConvertToRadians(v[3]), XMConvertToRadians(v[4]));
        return Answer{};
    });
    if (m_worldEditor) {
        m_chat.AddCommand("editor", "", "opens or closes the in-game editor", [this](const Args&) {
            ToggleWorldEditor();
            return Building() ? Answer{"Editor open. Pick something on the right and click into the world. -editor or Esc closes it."} : Answer{"Editor closed"};
        });
        m_chat.AddCommand("models", "[TEXT]", "what can be put into the world", [this, bad](const Args& a) {
            std::string names;
            for (const std::string& name : m_library->Names()) {
                if (name.find(a.Word(0)) != std::string::npos) {
                    names += (names.empty() ? "" : ", ") + name;
                }
            }
            return names.empty() ? bad("No model is called that") : Answer{names};
        });
        m_chat.AddCommand("put", "MODEL [X Y Z [YAW PITCH ROLL]]", "puts a model there, or where you look", [this, bad, good](const Args& a) {
            ObjectSpec spec;
            spec.model = std::string(a.Word(0));
            if (!m_library->Has(spec.model)) {
                return bad(std::format("There is no model '{}'. -models lists them", a.Word(0)));
            }
            if (a.Count() != 1 && a.Count() != 4 && a.Count() != 7) {
                return bad("-put MODEL [X Y Z [YAW PITCH ROLL]]");
            }
            if (a.Count() == 1) {
                const auto at = m_worldEditor->PlaceAt(CurrentPointer(), spec);
                if (!at) {
                    return bad("Look at a place first");
                }
                spec.position = *at;
            }
            for (size_t i = 1; i < a.Count(); ++i) {
                const auto n = a.Number(i);
                if (!n) {
                    return bad(std::format("'{}' is not a number", a.Word(i)));
                }
                (i <= 3 ? spec.position[i - 1] : spec.degrees[i - 4]) = *n;
            }
            const auto checked = ObjectSpec::Parse(spec.Text()); // within the limits
            if (!checked) {
                return bad(checked.error().message);
            }
            m_worldEditor->Add(*checked);
            return good(spec.model + " is being built");
        });
        m_chat.AddCommand("object", "SPEC", "any object, as in scene files: relief ..., road ..., model ...", [this, bad, good](const Args& a) {
            const auto spec = ObjectSpec::Parse(a.Text());
            if (!spec) {
                return bad(spec.error().message);
            }
            m_worldEditor->Add(*spec);
            return good(spec->Title() + " is being built");
        });
        m_chat.AddCommand("select", "", "selects what you look at, in the editor", [this, bad](const Args&) {
            const WorldPointer p = CurrentPointer();
            const auto hit = voxel::RaycastVoxels(m_world, p.origin, p.direction, 6000.0);
            const WorldObjects::Object* o = hit ? m_objects->At(hit->voxel, hit->value.material) : nullptr;
            if (!o) {
                return bad("That is not an object");
            }
            if (!Building()) {
                ToggleWorldEditor();
            }
            m_worldEditor->Select(o->id);
            return Answer{"Selected: " + o->spec.Title()};
        });
        m_chat.AddCommand("undo", "", "takes the last change of an object back", [this, bad](const Args&) {
            return m_worldEditor->Undo() ? Answer{"Undone"} : bad("Nothing to undo");
        });
        m_chat.AddCommand("redo", "", "does it again", [this, bad](const Args&) {
            return m_worldEditor->Redo() ? Answer{"Done again"} : bad("Nothing to redo");
        });
    }
    m_chatCommands = m_chat.CommandNames();
}

} // namespace nova
