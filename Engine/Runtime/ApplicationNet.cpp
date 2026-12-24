// The parts of the application for playing together (-host, -join): what this player does goes out, what
// the others do is done here too.
#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <fstream>
#include <iterator>

#include "Core/Log.h"
#include "Destruction/DestructionSystem.h"
#include "Editor/Editor.h"
#include "Renderer/Renderer.h"
#include "Runtime/Application.h"
#include "Runtime/DebrisSystem.h"
#include "Runtime/Multiplayer.h"
#include "Runtime/Player.h"
#include "Runtime/RemotePlayers.h"
#include "Runtime/Scene.h"
#include "Runtime/WaterSystem.h"
#include "Runtime/WorldSystem.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr f64 kStateSeconds = 0.05;
constexpr f64 kHourSeconds = 0.25;
constexpr u32 kNameColor = 0xFFFFFFFFu;

// Of the scene file, whatever its line ends are.
u64 HashOfFile(const std::filesystem::path& path) {
    std::ifstream file(path, std::ios::binary);
    u64 h = 0xCBF29CE484222325ull;
    for (auto c = std::istreambuf_iterator<char>(file); c != std::istreambuf_iterator<char>(); ++c) {
        if (*c != '\r') {
            h = (h ^ static_cast<u8>(*c)) * 0x100000001B3ull;
        }
    }
    return h;
}

std::optional<u16> ParsePort(std::string_view text) {
    u32 port = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), port);
    if (error != std::errc{} || end != text.data() + text.size() || port < 1024 || port > 65535) {
        return std::nullopt;
    }
    return static_cast<u16>(port);
}

std::filesystem::path NameFile(const std::filesystem::path& world) { return world.parent_path() / "player.txt"; }

} // namespace

void Application::SetUpMultiplayer() {
    if (!m_scene || !m_scene->hero || !m_objects) {
        return;
    }
    Multiplayer::Handler on;
    on.say = [this](std::string text, Chat::Tone tone) { m_chat.Say(std::move(text), tone); };
    on.joined = [this](PlayerId id) {
        m_hostsWorld = true;
        m_chat.Say(std::format("You are in, as {}. This is the host's world now.", m_net->NameOf(id)), Chat::Tone::Good);
    };
    on.left = [this] { m_others->Clear(); };
    on.gone = [this](PlayerId id) { m_others->Remove(id); };
    on.state = [this](PlayerId id, const PlayerState& state) { m_others->SetState(id, state); };
    on.shot = [this](PlayerId id, const RocketShot& shot) { m_others->Fire(id, shot); };
    on.blow = [this](PlayerId, const Blow& blow) { ApplyBlow(blow); };
    on.object = [this](ObjectId id, const std::optional<ObjectSpec>& spec) {
        if (m_hostsObjects) {
            m_laterObjects.emplace_back(id, spec); // once the host's list is taken over
        } else {
            m_objects->Change(id, spec);
        }
    };
    on.objects = [this](std::vector<std::pair<ObjectId, ObjectSpec>> list) { m_hostsObjects = std::move(list); };
    on.listObjects = [this] { return m_objects->List(); };
    on.hour = [this] { return m_editorSettings->hour; };
    on.setHour = [this](f32 hour) {
        m_targetHour.reset();
        m_editorSettings->hour = std::fmod(std::max(hour, 0.0f), 24.0f);
        m_editorSettings->dayMinutes = 0.0f; // the host's clock counts
    };
    on.chunk = [this](voxel::ChunkCoord coord, std::shared_ptr<voxel::Chunk> chunk) {
        if (!m_worldSystem->IsLoaded(coord)) {
            return; // compared again when it is
        }
        m_world.ReplaceChunk(coord, std::move(chunk));
        const voxel::VoxelCoord lo = voxel::ChunkOrigin(coord);
        m_water->NoteWorldChange(lo, {lo.x + voxel::kChunkEdge, lo.y + voxel::kChunkEdge, lo.z + voxel::kChunkEdge});
        m_chunksTaken = true;
    };
    m_net = std::make_unique<Multiplayer>(m_world, m_materials, std::move(on));
    m_others = std::make_unique<RemotePlayers>(
        *m_renderer, m_materials,
        RemotePlayers::Models{m_scene->hero->path, m_scene->launcher ? m_scene->launcher->path : std::filesystem::path{}, m_carKit});
    m_chunkStore->ForEach([&](voxel::ChunkCoord coord, const voxel::Chunk&) { m_net->Watch(coord); });
    if (std::ifstream file(NameFile(m_worldPath), std::ios::binary); file && !Unattended()) {
        m_net->SetName(std::string{std::istreambuf_iterator<char>(file), {}});
    }

    m_chat.SetTalk([this](const std::string& text) {
        m_chat.Say(m_net->Connected() ? std::format("{}: {}", m_net->Name(), text) : text, Chat::Tone::Talk);
        m_net->SendTalk(text);
    });
    using Answer = Chat::Answer;
    using Args = ChatArguments;
    m_chat.AddCommand("host", "[PORT] [local]", "lets others join your world (local: only from this computer)", [this](const Args& a) {
        u16 port = Multiplayer::kDefaultPort;
        bool local = false;
        for (size_t i = 0; i < a.Count(); ++i) {
            if (a.Word(i) == "local") {
                local = true;
            } else if (const auto p = ParsePort(a.Word(i))) {
                port = *p;
            } else {
                return Chat::Bad("-host [PORT] [local], the port from 1024 to 65535");
            }
        }
        if (m_net->Active()) {
            return Chat::Bad("You are already in a game. -leave ends it");
        }
        if (m_hostsWorld) {
            return Chat::Bad("This is still another host's world. Restart the game first");
        }
        if (auto hosted = m_net->Host(port, local, HashOfFile(m_desc.scenePath)); !hosted) {
            return Chat::Bad(hosted.error().message);
        }
        const std::string extra = port == Multiplayer::kDefaultPort ? "" : std::format(":{}", port);
        std::string text = "Others can join now with:";
        if (local) {
            text += " -join localhost" + extra;
        } else {
            for (const std::string& address : net::LocalAddresses()) {
                text += std::format(" -join {}{}", address, extra);
            }
        }
        return Chat::Good(std::move(text));
    });
    m_chat.AddCommand("join", "ADDRESS[:PORT]", "joins someone's world", [this](const Args& a) {
        if (a.Count() != 1) {
            return Chat::Bad("-join ADDRESS, as the host's -host shows it");
        }
        if (m_net->Active()) {
            return Chat::Bad("You are already in a game. -leave ends it");
        }
        std::string address(a.Word(0));
        u16 port = Multiplayer::kDefaultPort;
        if (const size_t colon = address.rfind(':'); colon != std::string::npos) {
            const auto p = ParsePort(std::string_view(address).substr(colon + 1));
            if (!p) {
                return Chat::Bad("The port is a number from 1024 to 65535");
            }
            port = *p;
            address.resize(colon);
        }
        if (auto joined = m_net->Join(address, port, HashOfFile(m_desc.scenePath)); !joined) {
            return Chat::Bad(joined.error().message);
        }
        return Answer{std::format("Connecting to {} ...", address)};
    });
    m_chat.AddCommand("leave", "", "leaves the game with the others", [this](const Args&) {
        if (!m_net->Active()) {
            return Chat::Bad("You are not in a game with others");
        }
        m_net->Leave();
        return Answer{"You are alone again"};
    });
    m_chat.AddCommand("name", "NAME", "what the others call you", [this](const Args& a) {
        if (a.Count() == 0) {
            return Answer{"You are " + m_net->Name()};
        }
        if (m_net->Active()) {
            return Chat::Bad("Choose a name before you host or join");
        }
        m_net->SetName(std::string(a.Text()));
        if (!Unattended()) {
            std::error_code ec;
            std::filesystem::create_directories(m_worldPath.parent_path(), ec);
            std::ofstream(NameFile(m_worldPath), std::ios::binary | std::ios::trunc) << m_net->Name();
        }
        return Chat::Good("You are " + m_net->Name());
    });
    m_chat.AddCommand("players", "", "who is here", [this](const Args&) {
        if (!m_net->Connected()) {
            return Answer{"You are alone. -host lets others join, -join ADDRESS joins them"};
        }
        std::string text = m_net->Name() + " (you)";
        for (const auto& [id, name] : m_net->Players()) {
            text += ", " + name;
        }
        return Answer{text};
    });
}

void Application::ApplyBlow(const Blow& blow) {
    using destruction::DestructionKind;
    std::optional<destruction::DestructionEvent> event;
    if (!blow.voxels.empty()) {
        event = m_destruction->Break(blow.voxels, blow.motion);
    } else if (blow.strike) {
        event = m_destruction->Strike(blow.center, *blow.strike, blow.radius, blow.power);
    } else if (blow.kind == DestructionKind::Explosion) {
        event = m_destruction->Explode(blow.center, blow.radius, blow.power);
    } else if (blow.kind == DestructionKind::Cut) {
        event = m_destruction->Cut(blow.center, blow.radius, blow.power);
    } else if (blow.kind == DestructionKind::Build) {
        event = m_destruction->Build(blow.center, blow.radius, m_materials.FindByName(blow.material).value_or(voxel::materials::Concrete));
    }
    if (event) {
        m_othersEvents.insert(event->id);
    }
}

void Application::TellOthers(const destruction::DestructionEvent& e) {
    using destruction::DestructionKind;
    if (m_othersEvents.erase(e.id) > 0 || !m_net || !m_net->Connected() || m_net->Players().empty() || e.voxelsChanged == 0) {
        return;
    }
    Blow blow;
    blow.kind = e.kind;
    if (e.motion) { // the car: exactly these
        blow.motion = *e.motion;
        if (!e.removed || e.copyRemoved) {
            return;
        }
        const voxel::DetachedCluster& grid = *e.removed;
        for (i32 y = 0; y < grid.size[1]; ++y) {
            for (i32 z = 0; z < grid.size[2]; ++z) {
                for (i32 x = 0; x < grid.size[0]; ++x) {
                    if (grid.materials[grid.Index(x, y, z)] != voxel::kAirMaterial) {
                        blow.voxels.push_back({grid.min.x + x, grid.min.y + y, grid.min.z + z});
                    }
                }
            }
        }
    } else if (e.kind == DestructionKind::Impact && !e.strike) {
        return; // debris: falls in every game by itself; the host's world counts
    } else {
        blow.center = e.center;
        blow.radius = e.radius;
        blow.power = e.power;
        blow.strike = e.strike;
        if (e.kind == DestructionKind::Build) {
            blow.material = m_materials.Find(voxel::materials::Concrete)->name;
        }
    }
    m_net->SendBlow(blow);
}

void Application::UpdateMultiplayer(f64 deltaSeconds) {
    if (!m_net || !m_net->Active()) {
        if (m_player) {
            (void)m_player->TakeShots();
        }
        return;
    }
    m_net->Update(deltaSeconds);
    if (!m_othersEvents.empty()) {
        LogDestructionEvents();
    }
    if (std::exchange(m_chunksTaken, false)) {
        m_debris->NoteBuilt();
        if (m_player) {
            m_player->Unstick();
        }
    }
    if (m_hostsObjects && !m_objects->IsBusy()) {
        m_objects->Adopt(std::move(*m_hostsObjects));
        m_hostsObjects.reset();
        for (auto& [id, spec] : std::exchange(m_laterObjects, {})) {
            m_objects->Change(id, std::move(spec));
        }
    }
    m_sinceHour += deltaSeconds;
    if (m_net->Hosting() && m_sinceHour >= kHourSeconds && std::abs(m_editorSettings->hour - m_hourTold) > 0.01f) {
        m_sinceHour = 0.0;
        m_hourTold = m_editorSettings->hour;
        m_net->SendHour(m_hourTold);
    }
    if (!m_player) {
        return;
    }
    for (const Player::Shot& shot : m_player->TakeShots()) {
        m_net->SendShot({shot.from, shot.direction});
    }
    m_sinceState += deltaSeconds;
    if (m_sinceState < kStateSeconds || !m_net->Connected() || m_net->Players().empty()) {
        return;
    }
    m_sinceState = std::min(m_sinceState - kStateSeconds, kStateSeconds);
    const Player::Look& look = m_player->CurrentLook();
    PlayerState state;
    state.action = look.action;
    state.hips = look.hips;
    state.orientation = look.orientation;
    state.carriesLauncher = look.carriesLauncher;
    state.visible = !look.inCar;
    if (const auto car = m_debris->CarNow(); car && (look.inCar || m_player->CarUsed())) {
        PlayerState::CarPose& pose = state.car.emplace();
        pose.body = {car->position, car->rotation};
        for (size_t i = 0; i < 4; ++i) {
            const auto& wheel = m_debris->CarWheels()[i];
            pose.lost[i] = !wheel;
            if (wheel) {
                pose.wheels[i] = {{static_cast<f32>(wheel->position[0]), static_cast<f32>(wheel->position[1]), static_cast<f32>(wheel->position[2])},
                                  wheel->rotation};
            }
        }
    }
    m_net->SendState(state);
}

void Application::ShowPlayers(f64 deltaSeconds) {
    if (!m_player) {
        return;
    }
    std::vector<RubbleInstance>& particles = m_player->Particles();
    if (m_net && m_net->Connected()) {
        m_others->Update(
            deltaSeconds, [this](const auto& from, const auto& direction, f64 reach) { return m_player->FirstHit(from, direction, reach); },
            [this](f64 x, f64 y, f64 z) { return m_water->View().SurfaceAt(x, y, z); });
        m_others->Show(m_camera.Position(), particles);
    }
    if (m_scene && m_scene->launcher) {
        m_renderer->SetParticles(particles);
    }
}

void Application::NamePlayers(EditorFrame& frame) const {
    if (!m_net || !m_net->Connected()) {
        return;
    }
    for (const RemotePlayers::Head& head : m_others->Heads()) {
        frame.marks.push_back({head.at, 0.0f, kNameColor, m_net->NameOf(head.id)});
    }
}

void Application::EndMultiplayer() {
    if (m_net) {
        m_net->Leave();
    }
    m_net.reset();
    m_others.reset();
}

} // namespace nova
