#pragma once

#include <DirectXMath.h>

#include <array>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "Destruction/DestructionSystem.h"
#include "Net/Connection.h"
#include "Runtime/Chat.h"
#include "Runtime/ChunkSync.h"
#include "Runtime/HeroRig.h"
#include "Runtime/ObjectSpec.h"

namespace nova {

using PlayerId = u8; // 1 = the host

// What others see of a player, many times a second.
struct PlayerState {
    HeroAction action;
    DirectX::XMFLOAT3 hips{};
    DirectX::XMFLOAT4 orientation{0, 0, 0, 1};
    bool carriesLauncher = false;
    bool visible = true; // false: sits behind dark glass
    struct Pose {
        DirectX::XMFLOAT3 position{};
        DirectX::XMFLOAT4 rotation{0, 0, 0, 1};
    };
    struct CarPose {
        Pose body; // of the corner of its grid
        std::array<Pose, 4> wheels;
        std::array<bool, 4> lost{};
    };
    std::optional<CarPose> car;
};

// Something was broken or built.
struct Blow {
    destruction::DestructionKind kind = destruction::DestructionKind::Explosion;
    voxel::VoxelSpacePoint center{};
    f32 radius = 0.0f, power = 0.0f; // voxels
    std::optional<voxel::VoxelSpacePoint> strike;
    std::string material;                  // of Build
    std::vector<voxel::VoxelCoord> voxels; // broken out one by one by what ran into them (then the rest is unused)
    std::array<f32, 3> motion{};
};

struct RocketShot {
    voxel::VoxelSpacePoint from{}, direction{};
};

// Several people in one world. One of them hosts; the others connect to that computer (TCP) and have the
// same scene. Everybody simulates everything: what players do is sent around and done in every game, and
// the host's world is what counts where the results differ (see ChunkSync).
//
// Everything that arrives is checked: another game may be old, broken or hostile. Main thread only.
class Multiplayer {
public:
    static constexpr u16 kDefaultPort = 27315;
    static constexpr u32 kProtocol = 1;
    static constexpr size_t kMaxPlayers = 8;
    static constexpr size_t kMaxNameBytes = 24;

    // What happens in this game when something arrives. All must be set.
    struct Handler {
        std::function<void(std::string, Chat::Tone)> say;
        std::function<void(PlayerId)> joined;      // this game is in, with this id
        std::function<void()> left;                // and out again
        std::function<void(PlayerId)> gone;        // another player
        std::function<void(PlayerId, const PlayerState&)> state;
        std::function<void(PlayerId, const Blow&)> blow;
        std::function<void(PlayerId, const RocketShot&)> shot;
        std::function<void(ObjectId, const std::optional<ObjectSpec>&)> object;
        std::function<void(std::vector<std::pair<ObjectId, ObjectSpec>>)> objects; // all there are, on joining
        std::function<std::string()> listObjects;  // WorldObjects::List
        std::function<f32()> hour;
        std::function<void(f32)> setHour;
        // Puts a chunk of the host's into the world (null = air).
        std::function<void(voxel::ChunkCoord, std::shared_ptr<voxel::Chunk>)> chunk;
    };

    Multiplayer(const voxel::VoxelWorld& world, const voxel::MaterialRegistry& materials, Handler handler)
        : m_world(world), m_materials(materials), m_handler(std::move(handler)) {}

    // `sceneHash`: only games in the same scene can play together.
    Result<void> Host(u16 port, bool thisComputerOnly, u64 sceneHash);
    Result<void> Join(const std::string& address, u16 port, u64 sceneHash);
    void Leave();
    void Update(f64 deltaSeconds);

    void SetName(std::string name);
    [[nodiscard]] std::string Name() const; // "Player 2" if none was chosen
    [[nodiscard]] std::string NameOf(PlayerId id) const;

    [[nodiscard]] bool Active() const { return m_role != Role::None; }
    [[nodiscard]] bool Hosting() const { return m_role == Role::Host; }
    [[nodiscard]] bool Joined() const { return m_role == Role::Client && m_id != 0; }
    [[nodiscard]] bool Connected() const { return Hosting() || Joined(); }
    [[nodiscard]] PlayerId Id() const { return m_id; }
    [[nodiscard]] u16 Port() const { return m_listener ? m_listener->Port() : u16{0}; }
    [[nodiscard]] const std::map<PlayerId, std::string>& Players() const { return m_players; } // the others

    // What this player does. Nothing happens unless connected.
    void SendState(const PlayerState& state);
    void SendTalk(const std::string& text);
    void SendBlow(const Blow& blow);
    void SendShot(const RocketShot& shot);
    void SendObject(ObjectId id, const std::optional<ObjectSpec>& spec);
    void SendHour(f32 hour); // the host's
    // Chunks that differ from the scene though nobody changed them in this game: from a saved world.
    void Watch(voxel::ChunkCoord coord);

    struct Stats {
        u64 chunksSent = 0, chunksTaken = 0, chunksRefused = 0, messages = 0;
    };
    [[nodiscard]] const Stats& GetStats() const { return m_stats; }

private:
    enum class Role : u8 { None, Host, Client };
    enum class Type : u8 { Hello = 1, Welcome, Refused, PlayerJoined, PlayerLeft, State, Talk, Shot, Blow, Object, Hour, Hashes, Ask, Chunk };
    struct Peer {
        std::unique_ptr<net::Connection> connection;
        PlayerId id = 0; // 0 = has not said hello yet
        f64 silent = 0.0; // seconds
        f64 allowance = 0.0; // of blows and the like
        std::deque<ChunkHashes::Hash> toTell;
        std::deque<voxel::ChunkCoord> toSend;
    };
    static void Send(Peer& peer, Type type, const net::PacketWriter& body);
    void SendAll(Type type, const net::PacketWriter& body, PlayerId except = 0);
    void Refuse(Peer& peer, std::string why);
    void Receive(Peer& peer, const net::Message& message);
    void ReceiveAsHost(Peer& peer, Type type, net::PacketReader& in);
    void ReceiveAsClient(Peer& peer, Type type, net::PacketReader& in);
    // What everybody may send; `raw` goes on to the others if this is the host.
    void ReceiveDeed(Peer& peer, PlayerId from, Type type, net::PacketReader& in, std::span<const u8> raw);
    void Welcome(Peer& peer, net::PacketReader& in);
    void UpdateChunks(f64 deltaSeconds);
    void Drop(Peer& peer);
    void End(const std::string& why);

    const voxel::VoxelWorld& m_world;
    const voxel::MaterialRegistry& m_materials;
    Handler m_handler;
    Role m_role = Role::None;
    u64 m_sceneHash = 0;
    std::string m_name;
    std::string m_refusal; // what the host said
    PlayerId m_id = 0;
    std::map<PlayerId, std::string> m_players;
    std::unique_ptr<net::Listener> m_listener;
    std::vector<Peer> m_peers; // of a client: only the host
    std::unique_ptr<ChunkHashes> m_hashes;
    std::vector<voxel::ChunkCoord> m_watch;
    std::unordered_map<voxel::ChunkCoord, u64, voxel::ChunkCoordHash> m_told; // what the host has
    std::deque<std::pair<f64, voxel::ChunkCoord>> m_askAgain;
    f64 m_seconds = 0.0;
    Stats m_stats;
};

} // namespace nova
