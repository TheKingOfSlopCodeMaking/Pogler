#include "Runtime/Multiplayer.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>

#include "Core/Log.h"
#include "Runtime/WorldObjects.h"

using namespace DirectX;

namespace nova {
namespace {

constexpr u32 kMagic = 0x41564F4E; // "NOVA"
constexpr f64 kSilentSeconds = 40.0;
constexpr f64 kHelloSeconds = 10.0;
constexpr size_t kMaxVoxels = 100'000;            // of one blow
constexpr size_t kMaxHashes = 2000;               // per message
constexpr size_t kChunksPerFrame = 6;
constexpr size_t kMaxWaitingBytes = 256 * 1024;   // more chunks only when the network took the last ones
constexpr f64 kMaxPosition = 1.0e6;               // voxels
constexpr f32 kMaxRadius = 400.0f;                // voxels
constexpr f64 kDeedsPerSecond = 300.0;            // of one player; the laser works in every frame
constexpr size_t kMaxSpec = 8 * 1024;
constexpr f64 kAskAgainSeconds = 4.0;

void Put(net::PacketWriter& w, const XMFLOAT3& v) {
    w.Put(v.x);
    w.Put(v.y);
    w.Put(v.z);
}
void Put(net::PacketWriter& w, const XMFLOAT4& v) {
    w.Put(v.x);
    w.Put(v.y);
    w.Put(v.z);
    w.Put(v.w);
}
void Put(net::PacketWriter& w, const voxel::VoxelSpacePoint& p) {
    for (const f64 v : p) {
        w.Put(v);
    }
}
void Put(net::PacketWriter& w, const voxel::ChunkCoord& c) {
    w.Put(static_cast<i16>(c.x));
    w.Put(static_cast<i16>(c.y));
    w.Put(static_cast<i16>(c.z));
}
XMFLOAT3 GetVector(net::PacketReader& r) {
    XMFLOAT3 v;
    v.x = r.Get<f32>();
    v.y = r.Get<f32>();
    v.z = r.Get<f32>();
    return v;
}
XMFLOAT4 GetRotation(net::PacketReader& r) {
    XMFLOAT4 q;
    q.x = r.Get<f32>();
    q.y = r.Get<f32>();
    q.z = r.Get<f32>();
    q.w = r.Get<f32>();
    const XMVECTOR v = XMLoadFloat4(&q);
    const f32 length = XMVectorGetX(XMVector4Length(v));
    if (!(length > 0.1f && length < 10.0f)) {
        return {0, 0, 0, 1};
    }
    XMStoreFloat4(&q, XMVectorScale(v, 1.0f / length));
    return q;
}
voxel::VoxelSpacePoint GetPoint(net::PacketReader& r) {
    voxel::VoxelSpacePoint p{};
    for (f64& v : p) {
        v = std::clamp(r.Get<f64>(), -kMaxPosition, kMaxPosition);
    }
    return p;
}
std::optional<voxel::VoxelSpacePoint> GetDirection(net::PacketReader& r) {
    voxel::VoxelSpacePoint d = GetPoint(r);
    const f64 length = std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
    if (!(length > 1e-3)) {
        return std::nullopt;
    }
    return voxel::VoxelSpacePoint{d[0] / length, d[1] / length, d[2] / length};
}
voxel::ChunkCoord GetChunkCoord(net::PacketReader& r) {
    voxel::ChunkCoord c;
    c.x = r.Get<i16>();
    c.y = r.Get<i16>();
    c.z = r.Get<i16>();
    return c;
}

void Put(net::PacketWriter& w, const PlayerState& s) {
    const HeroAction& a = s.action;
    w.Put(a.kind);
    for (const f32 v : {a.speed, a.stride, a.moveYaw, a.time, a.swing, a.lookPitch, a.lookYaw, std::min(a.sinceShot, 1000.0f)}) {
        w.Put(v);
    }
    w.Put(static_cast<u8>((a.launcher ? 1 : 0) | (s.carriesLauncher ? 2 : 0) | (s.visible ? 4 : 0) | (s.car ? 8 : 0)));
    Put(w, s.hips);
    Put(w, s.orientation);
    if (s.car) {
        Put(w, s.car->body.position);
        Put(w, s.car->body.rotation);
        for (size_t i = 0; i < 4; ++i) {
            w.Put(static_cast<u8>(s.car->lost[i] ? 1 : 0));
            Put(w, s.car->wheels[i].position);
            Put(w, s.car->wheels[i].rotation);
        }
    }
}
PlayerState GetState(net::PacketReader& r) {
    PlayerState s;
    HeroAction& a = s.action;
    a.kind = static_cast<HeroAction::Kind>(std::min(r.Get<u8>(), static_cast<u8>(HeroAction::Kind::Sit)));
    for (f32* v : {&a.speed, &a.stride, &a.moveYaw, &a.time, &a.swing, &a.lookPitch, &a.lookYaw, &a.sinceShot}) {
        *v = r.Get<f32>();
    }
    const u8 flags = r.Get<u8>();
    a.launcher = (flags & 1) != 0;
    s.carriesLauncher = (flags & 2) != 0;
    s.visible = (flags & 4) != 0;
    s.hips = GetVector(r);
    s.orientation = GetRotation(r);
    if ((flags & 8) != 0) {
        PlayerState::CarPose& car = s.car.emplace();
        car.body.position = GetVector(r);
        car.body.rotation = GetRotation(r);
        for (size_t i = 0; i < 4; ++i) {
            car.lost[i] = r.GetBool();
            car.wheels[i].position = GetVector(r);
            car.wheels[i].rotation = GetRotation(r);
        }
    }
    return s;
}

void Put(net::PacketWriter& w, const Blow& b) {
    w.Put(b.kind);
    w.Put(static_cast<u8>((b.strike ? 1 : 0) | (b.voxels.empty() ? 0 : 2)));
    if (!b.voxels.empty()) {
        voxel::VoxelCoord lo = b.voxels.front();
        for (const voxel::VoxelCoord& v : b.voxels) {
            lo = {std::min(lo.x, v.x), std::min(lo.y, v.y), std::min(lo.z, v.z)};
        }
        w.Put(lo.x);
        w.Put(lo.y);
        w.Put(lo.z);
        for (const f32 m : b.motion) {
            w.Put(m);
        }
        const size_t count = std::min(b.voxels.size(), kMaxVoxels);
        w.Put(static_cast<u32>(count));
        for (size_t i = 0; i < count; ++i) {
            const voxel::VoxelCoord& v = b.voxels[i];
            w.Put(static_cast<u16>(std::min(v.x - lo.x, 0xFFFF)));
            w.Put(static_cast<u16>(std::min(v.y - lo.y, 0xFFFF)));
            w.Put(static_cast<u16>(std::min(v.z - lo.z, 0xFFFF)));
        }
        return;
    }
    Put(w, b.center);
    w.Put(b.radius);
    w.Put(b.power);
    if (b.strike) {
        Put(w, *b.strike);
    }
    w.PutText(b.material);
}
std::optional<Blow> GetBlow(net::PacketReader& r) {
    Blow b;
    const u8 kind = r.Get<u8>();
    if (kind > static_cast<u8>(destruction::DestructionKind::Build)) {
        return std::nullopt;
    }
    b.kind = static_cast<destruction::DestructionKind>(kind);
    const u8 flags = r.Get<u8>();
    if ((flags & 2) != 0) {
        const auto coordinate = [&] { return std::clamp(r.Get<i32>(), -static_cast<i32>(kMaxPosition), static_cast<i32>(kMaxPosition)); };
        voxel::VoxelCoord lo;
        lo.x = coordinate();
        lo.y = coordinate();
        lo.z = coordinate();
        for (f32& m : b.motion) {
            m = std::clamp(r.Get<f32>(), -1.0e4f, 1.0e4f);
        }
        const size_t count = r.Get<u32>();
        if (count == 0 || count > kMaxVoxels || r.Left() != count * 6) {
            return std::nullopt;
        }
        b.voxels.reserve(count);
        voxel::VoxelCoord hi = lo;
        for (size_t i = 0; i < count; ++i) {
            voxel::VoxelCoord v = lo;
            v.x += r.Get<u16>();
            v.y += r.Get<u16>();
            v.z += r.Get<u16>();
            hi = {std::max(hi.x, v.x), std::max(hi.y, v.y), std::max(hi.z, v.z)};
            b.voxels.push_back(v);
        }
        // They came from one crash: not from all over the world (their box is held in memory).
        if (i64{hi.x - lo.x + 1} * (hi.y - lo.y + 1) * (hi.z - lo.z + 1) > 40'000'000) {
            return std::nullopt;
        }
    } else {
        b.center = GetPoint(r);
        b.radius = r.Get<f32>();
        b.power = r.Get<f32>();
        if ((flags & 1) != 0) {
            b.strike = GetDirection(r);
        }
        b.material = r.GetText(200);
        if (!(b.radius > 0.0f && b.radius <= kMaxRadius && b.power >= 0.0f && b.power <= 100.0f)) {
            return std::nullopt;
        }
    }
    return r.Complete() ? std::optional(std::move(b)) : std::nullopt;
}

} // namespace

void Multiplayer::SetName(std::string name) { m_name = CleanMessage(name, kMaxNameBytes); }

std::string Multiplayer::Name() const { return m_name.empty() ? std::format("Player {}", std::max<int>(m_id, 1)) : m_name; }

std::string Multiplayer::NameOf(PlayerId id) const {
    if (id == m_id) {
        return Name();
    }
    const auto at = m_players.find(id);
    return at != m_players.end() ? at->second : std::format("Player {}", id);
}

Result<void> Multiplayer::Host(u16 port, bool thisComputerOnly, u64 sceneHash) {
    Leave();
    auto listener = net::Listener::Create(port, thisComputerOnly);
    if (!listener) {
        return std::unexpected(listener.error());
    }
    m_listener = std::move(*listener);
    m_role = Role::Host;
    m_id = 1;
    m_sceneHash = sceneHash;
    m_hashes = std::make_unique<ChunkHashes>(m_world, m_materials);
    for (const voxel::ChunkCoord& c : m_watch) {
        m_hashes->Watch(c);
    }
    NOVA_LOG_INFO("Multiplayer: hosting on port {}{}", m_listener->Port(), thisComputerOnly ? " (this computer only)" : "");
    return {};
}

Result<void> Multiplayer::Join(const std::string& address, u16 port, u64 sceneHash) {
    Leave();
    auto connection = net::Connection::Connect(address, port);
    if (!connection) {
        return std::unexpected(connection.error());
    }
    Peer host;
    host.connection = std::move(*connection);
    m_role = Role::Client;
    m_id = 0;
    m_refusal.clear();
    m_sceneHash = sceneHash;
    net::PacketWriter hello;
    hello.Put(kMagic);
    hello.Put(kProtocol);
    hello.Put(sceneHash);
    hello.PutText(m_name);
    Send(host, Type::Hello, hello);
    m_peers.push_back(std::move(host));
    NOVA_LOG_INFO("Multiplayer: connecting to {} port {}", address, port);
    return {};
}

void Multiplayer::Leave() {
    if (m_role == Role::None) {
        return;
    }
    for (Peer& p : m_peers) {
        p.connection->Close();
    }
    End({});
}

void Multiplayer::End(const std::string& why) {
    const bool was = Connected();
    if (m_hashes) { // the same in all logs if the worlds were the same
        u64 all = 0;
        const auto hashes = m_hashes->All();
        for (const auto& [coord, hash] : hashes) {
            all += hash * (voxel::ChunkCoordHash{}(coord) | 1);
        }
        NOVA_LOG_INFO("Multiplayer: {} chunks compared (sum {:016x}), {} sent, {} taken over, {} refused, {} messages", hashes.size(), all,
                      m_stats.chunksSent, m_stats.chunksTaken, m_stats.chunksRefused, m_stats.messages);
    }
    const auto players = std::exchange(m_players, {});
    m_role = Role::None;
    m_id = 0;
    m_peers.clear();
    m_listener.reset();
    m_hashes.reset();
    m_told.clear();
    m_askAgain.clear();
    for (const auto& [id, name] : players) {
        m_handler.gone(id);
    }
    NOVA_LOG_INFO("Multiplayer: over{}{}", why.empty() ? "" : ": ", why);
    if (!why.empty()) {
        m_handler.say(why, Chat::Tone::Error);
    }
    if (was) {
        m_handler.left();
    }
}

void Multiplayer::Send(Peer& peer, Type type, const net::PacketWriter& body) { peer.connection->Send(static_cast<u8>(type), body.Bytes()); }

void Multiplayer::SendAll(Type type, const net::PacketWriter& body, PlayerId except) {
    for (Peer& p : m_peers) {
        if ((p.id != 0 && p.id != except) || (m_role == Role::Client && m_id != 0)) {
            Send(p, type, body);
        }
    }
}

void Multiplayer::Refuse(Peer& peer, std::string why) {
    net::PacketWriter w;
    w.PutText(why);
    Send(peer, Type::Refused, w);
    peer.connection->Close();
    NOVA_LOG_INFO("Multiplayer: {} was refused: {}", peer.connection->Address(), why);
}

void Multiplayer::Update(f64 deltaSeconds) {
    m_seconds += deltaSeconds;
    if (m_role == Role::None) {
        return;
    }
    if (m_listener) {
        while (auto connection = m_listener->Accept()) {
            Peer p;
            p.connection = std::move(connection);
            if (m_peers.size() >= 2 * kMaxPlayers) {
                continue; // closes it
            }
            m_peers.push_back(std::move(p));
        }
    }
    for (Peer& p : m_peers) {
        p.silent += deltaSeconds;
        p.allowance = std::min(p.allowance + deltaSeconds * kDeedsPerSecond, kDeedsPerSecond);
        p.connection->Poll();
    }
    // Handlers may do anything but leave from in here.
    for (Peer& p : m_peers) {
        while (auto message = p.connection->Receive()) {
            if (!m_refusal.empty()) {
                break;
            }
            p.silent = 0.0;
            ++m_stats.messages;
            Receive(p, *message);
        }
        if (p.connection->GetState() != net::Connection::State::Closed && p.silent > (p.id == 0 && m_role == Role::Host ? kHelloSeconds : kSilentSeconds)) {
            NOVA_LOG_WARN("Multiplayer: nothing heard from {} for {:.0f} s", p.connection->Address(), p.silent);
            p.connection->Close(false);
        }
    }
    if (m_role == Role::Client) {
        if (m_peers.front().connection->GetState() == net::Connection::State::Closed) {
            const std::string reason = m_refusal.empty() ? m_peers.front().connection->Reason() : m_refusal;
            End(std::format("{}: {}", m_id != 0 ? "Disconnected" : "Could not join", reason.empty() ? "no answer" : reason));
            return;
        }
    } else {
        for (size_t i = 0; i < m_peers.size();) {
            if (m_peers[i].connection->GetState() == net::Connection::State::Closed) {
                Peer gone = std::move(m_peers[i]);
                m_peers.erase(m_peers.begin() + static_cast<std::ptrdiff_t>(i));
                Drop(gone);
            } else {
                ++i;
            }
        }
    }
    UpdateChunks(deltaSeconds);
}

void Multiplayer::Drop(Peer& peer) {
    if (peer.id == 0) {
        return;
    }
    const std::string name = NameOf(peer.id);
    m_players.erase(peer.id);
    net::PacketWriter w;
    w.Put(peer.id);
    SendAll(Type::PlayerLeft, w);
    m_handler.gone(peer.id);
    m_handler.say(name + " left", Chat::Tone::Info);
    NOVA_LOG_INFO("Multiplayer: player {} left: {}", peer.id, peer.connection->Reason());
}

void Multiplayer::Receive(Peer& peer, const net::Message& message) {
    if (message.type == 0 || message.type > static_cast<u8>(Type::Chunk)) {
        return;
    }
    const Type type = static_cast<Type>(message.type);
    net::PacketReader in(message.body);
    if (type == Type::State || type == Type::Talk || type == Type::Blow || type == Type::Shot || type == Type::Object) {
        if (m_id == 0 || (m_role == Role::Host && peer.id == 0)) {
            return;
        }
        const PlayerId claimed = in.Get<u8>();
        const PlayerId from = m_role == Role::Host ? peer.id : claimed; // nobody speaks for others
        if (m_role == Role::Client && (from == m_id || !m_players.contains(from))) {
            return;
        }
        ReceiveDeed(peer, from, type, in, message.body);
    } else if (m_role == Role::Host) {
        ReceiveAsHost(peer, type, in);
    } else {
        ReceiveAsClient(peer, type, in);
    }
}

void Multiplayer::ReceiveDeed(Peer& peer, PlayerId from, Type type, net::PacketReader& in, std::span<const u8> raw) {
    if (m_role == Role::Host && type != Type::State) {
        const f64 price = type == Type::Talk ? 30.0 : 1.0;
        if (peer.allowance < price) {
            return;
        }
        peer.allowance -= price;
    }
    switch (type) {
    case Type::State: {
        const PlayerState state = GetState(in);
        if (!in.Complete()) {
            return;
        }
        m_handler.state(from, state);
        break;
    }
    case Type::Talk: {
        const std::string text = CleanMessage(in.GetText(4 * Chat::kMaxLetters));
        if (!in.Complete() || text.empty()) {
            return;
        }
        m_handler.say(std::format("{}: {}", NameOf(from), text), Chat::Tone::Talk);
        break;
    }
    case Type::Shot: {
        RocketShot shot;
        shot.from = GetPoint(in);
        const auto direction = GetDirection(in);
        if (!in.Complete() || !direction) {
            return;
        }
        shot.direction = *direction;
        m_handler.shot(from, shot);
        break;
    }
    case Type::Blow: {
        const auto blow = GetBlow(in);
        if (!blow) {
            return;
        }
        m_handler.blow(from, *blow);
        break;
    }
    case Type::Object: {
        const ObjectId id = in.Get<u64>();
        const std::string text = in.GetText(kMaxSpec);
        if (!in.Complete() || id == 0) {
            return;
        }
        std::optional<ObjectSpec> spec;
        if (!text.empty()) {
            auto parsed = ObjectSpec::Parse(text);
            if (!parsed) {
                return;
            }
            spec = std::move(*parsed);
        }
        m_handler.object(id, spec);
        break;
    }
    default: return;
    }
    if (m_role == Role::Host && m_peers.size() > 1) {
        net::PacketWriter w;
        w.Put(from);
        w.PutBytes(raw.subspan(1));
        SendAll(type, w, from);
    }
}

void Multiplayer::Welcome(Peer& peer, net::PacketReader& in) {
    const u32 magic = in.Get<u32>(), protocol = in.Get<u32>();
    const u64 scene = in.Get<u64>();
    std::string name = CleanMessage(in.GetText(4 * kMaxNameBytes), kMaxNameBytes);
    if (!in.Ok() || magic != kMagic) {
        peer.connection->Close(false);
        return;
    }
    if (protocol != kProtocol) {
        Refuse(peer, "the two games are different versions");
        return;
    }
    if (scene != m_sceneHash) {
        Refuse(peer, "the host plays in a different scene");
        return;
    }
    PlayerId id = 2;
    while (m_players.contains(id)) {
        ++id;
    }
    if (id > kMaxPlayers) {
        Refuse(peer, "the game is full");
        return;
    }
    if (name.empty()) {
        name = std::format("Player {}", id);
    }
    net::PacketWriter w;
    w.Put(id);
    w.Put(m_handler.hour());
    w.Put(static_cast<u8>(m_players.size() + 1));
    w.Put(m_id);
    w.PutText(Name());
    for (const auto& [other, otherName] : m_players) {
        w.Put(other);
        w.PutText(otherName);
    }
    const std::string objects = m_handler.listObjects();
    w.Put(static_cast<u32>(objects.size()));
    w.PutBytes({reinterpret_cast<const u8*>(objects.data()), objects.size()});
    if (w.Size() > net::kMaxMessageBytes) {
        Refuse(peer, "this world has too many objects");
        return;
    }
    Send(peer, Type::Welcome, w);

    net::PacketWriter joined;
    joined.Put(id);
    joined.PutText(name);
    SendAll(Type::PlayerJoined, joined);
    peer.id = id;
    m_players[id] = name;
    const auto all = m_hashes->All();
    peer.toTell.assign(all.begin(), all.end());
    m_handler.say(name + " joined", Chat::Tone::Good);
    NOVA_LOG_INFO("Multiplayer: player {} joined from {}; {} changed chunks", id, peer.connection->Address(), all.size());
}

void Multiplayer::ReceiveAsHost(Peer& peer, Type type, net::PacketReader& in) {
    if (type == Type::Hello && peer.id == 0) {
        Welcome(peer, in);
    } else if (type == Type::Ask && peer.id != 0) {
        const size_t count = in.Get<u16>();
        for (size_t i = 0; i < std::min(count, kMaxHashes); ++i) {
            const voxel::ChunkCoord coord = GetChunkCoord(in);
            const u64 hash = in.Get<u64>();
            if (!in.Ok()) {
                return;
            }
            // At rest here: it either is the same or goes there. Else everybody is told once it is.
            if (const auto mine = m_hashes->Find(coord); !mine) {
                m_hashes->Watch(coord);
            } else if (*mine != hash && peer.toSend.size() < 200'000) {
                peer.toSend.push_back(coord);
            }
        }
    }
}

void Multiplayer::ReceiveAsClient(Peer& peer, Type type, net::PacketReader& in) {
    switch (type) {
    case Type::Refused: {
        m_refusal = CleanMessage(in.GetText(200)); // Update ends it: the peers are being gone through
        peer.connection->Close(false);
        break;
    }
    case Type::Welcome: {
        if (m_id != 0) {
            return;
        }
        const PlayerId id = in.Get<u8>();
        const f32 hour = in.Get<f32>();
        std::map<PlayerId, std::string> players;
        const size_t count = in.Get<u8>();
        for (size_t i = 0; i < count && in.Ok(); ++i) {
            const PlayerId other = in.Get<u8>();
            players[other] = CleanMessage(in.GetText(4 * kMaxNameBytes), kMaxNameBytes);
        }
        const size_t bytes = in.Get<u32>();
        const auto text = in.GetBytes(bytes);
        if (!in.Complete() || id < 2 || id > kMaxPlayers) {
            peer.connection->Close(false);
            return;
        }
        auto objects = WorldObjects::ReadList({reinterpret_cast<const char*>(text.data()), text.size()});
        if (!objects) {
            NOVA_LOG_WARN("Multiplayer: the host's objects cannot be read: {}", objects.error().message);
            peer.connection->Close(false);
            return;
        }
        m_id = id;
        peer.id = 1;
        m_players = std::move(players);
        m_hashes = std::make_unique<ChunkHashes>(m_world, m_materials);
        for (const voxel::ChunkCoord& c : m_watch) {
            m_hashes->Watch(c);
        }
        NOVA_LOG_INFO("Multiplayer: joined as player {}, {} objects", id, objects->size());
        m_handler.setHour(hour);
        m_handler.objects(std::move(*objects));
        m_handler.joined(id);
        break;
    }
    case Type::PlayerJoined: {
        const PlayerId id = in.Get<u8>();
        const std::string name = CleanMessage(in.GetText(4 * kMaxNameBytes), kMaxNameBytes);
        if (in.Complete() && m_id != 0 && id != m_id && id <= kMaxPlayers) {
            m_players[id] = name;
            m_handler.say(name + " joined", Chat::Tone::Good);
        }
        break;
    }
    case Type::PlayerLeft: {
        const PlayerId id = in.Get<u8>();
        if (in.Complete() && m_players.contains(id)) {
            m_handler.say(NameOf(id) + " left", Chat::Tone::Info);
            m_players.erase(id);
            m_handler.gone(id);
        }
        break;
    }
    case Type::Hour: {
        const f32 hour = in.Get<f32>();
        if (in.Complete() && m_id != 0) {
            m_handler.setHour(std::clamp(hour, 0.0f, 24.0f));
        }
        break;
    }
    case Type::Hashes: {
        const size_t count = in.Get<u16>();
        for (size_t i = 0; i < count && m_hashes; ++i) {
            const voxel::ChunkCoord coord = GetChunkCoord(in);
            const u64 hash = in.Get<u64>();
            if (!in.Ok()) {
                return;
            }
            m_told[coord] = hash;
            m_hashes->Watch(coord);
            if (const auto mine = m_hashes->Find(coord); mine && *mine != hash) {
                m_askAgain.emplace_front(m_seconds, coord); // right away
            }
        }
        break;
    }
    case Type::Chunk: {
        const voxel::ChunkCoord coord = GetChunkCoord(in);
        if (!m_hashes || !in.Ok() || !m_hashes->Find(coord)) {
            return; // something is happening there; it is compared again afterwards
        }
        auto chunk = ReadChunk(in, m_materials);
        if (!chunk) {
            if (++m_stats.chunksRefused <= 5) {
                NOVA_LOG_WARN("Multiplayer: a chunk could not be taken over: {}", chunk.error().message);
            }
            m_askAgain.emplace_back(m_seconds + kAskAgainSeconds, coord);
            return;
        }
        ++m_stats.chunksTaken;
        m_handler.chunk(coord, std::move(*chunk));
        break;
    }
    default: break;
    }
}

void Multiplayer::UpdateChunks(f64 deltaSeconds) {
    if (!m_hashes) {
        return;
    }
    m_hashes->Update(deltaSeconds);
    const auto settled = m_hashes->TakeSettled();
    const auto putHashes = [](net::PacketWriter& w, std::span<const ChunkHashes::Hash> list) {
        w.Put(static_cast<u16>(list.size()));
        for (const auto& [coord, hash] : list) {
            Put(w, coord);
            w.Put(hash);
        }
    };
    if (m_role == Role::Host) {
        for (Peer& p : m_peers) {
            if (p.id == 0) {
                continue;
            }
            p.toTell.insert(p.toTell.end(), settled.begin(), settled.end());
            if (!p.toTell.empty() && p.connection->Waiting() < kMaxWaitingBytes) {
                const size_t count = std::min(p.toTell.size(), kMaxHashes);
                const std::vector<ChunkHashes::Hash> part(p.toTell.begin(), p.toTell.begin() + static_cast<std::ptrdiff_t>(count));
                p.toTell.erase(p.toTell.begin(), p.toTell.begin() + static_cast<std::ptrdiff_t>(count));
                net::PacketWriter w;
                putHashes(w, part);
                Send(p, Type::Hashes, w);
            }
            for (size_t i = 0; i < kChunksPerFrame && !p.toSend.empty() && p.connection->Waiting() < kMaxWaitingBytes; ++i) {
                net::PacketWriter w;
                Put(w, p.toSend.front());
                WriteChunk(w, m_world.FindChunk(p.toSend.front()), m_materials);
                p.toSend.pop_front();
                Send(p, Type::Chunk, w);
                ++m_stats.chunksSent;
            }
        }
        return;
    }
    // Ask about what is different here, or what the host may not know to be changed.
    std::vector<ChunkHashes::Hash> ask;
    for (const auto& [coord, hash] : settled) {
        const auto told = m_told.find(coord);
        if (told == m_told.end() || told->second != hash) {
            ask.emplace_back(coord, hash);
        }
    }
    while (!m_askAgain.empty() && m_askAgain.front().first <= m_seconds && ask.size() < kMaxHashes) {
        const voxel::ChunkCoord coord = m_askAgain.front().second;
        m_askAgain.pop_front();
        if (const auto mine = m_hashes->Find(coord)) {
            ask.emplace_back(coord, *mine);
        }
    }
    for (size_t at = 0; at < ask.size(); at += kMaxHashes) {
        net::PacketWriter w;
        putHashes(w, std::span(ask).subspan(at, std::min(kMaxHashes, ask.size() - at)));
        Send(m_peers.front(), Type::Ask, w);
    }
}

void Multiplayer::Watch(voxel::ChunkCoord coord) {
    m_watch.push_back(coord);
    if (m_hashes) {
        m_hashes->Watch(coord);
    }
}

void Multiplayer::SendState(const PlayerState& state) {
    if (Connected()) {
        net::PacketWriter w;
        w.Put(m_id);
        Put(w, state);
        SendAll(Type::State, w);
    }
}

void Multiplayer::SendTalk(const std::string& text) {
    if (Connected()) {
        net::PacketWriter w;
        w.Put(m_id);
        w.PutText(text);
        SendAll(Type::Talk, w);
    }
}

void Multiplayer::SendBlow(const Blow& blow) {
    if (Connected()) {
        net::PacketWriter w;
        w.Put(m_id);
        Put(w, blow);
        SendAll(Type::Blow, w);
    }
}

void Multiplayer::SendShot(const RocketShot& shot) {
    if (Connected()) {
        net::PacketWriter w;
        w.Put(m_id);
        Put(w, shot.from);
        Put(w, shot.direction);
        SendAll(Type::Shot, w);
    }
}

void Multiplayer::SendObject(ObjectId id, const std::optional<ObjectSpec>& spec) {
    if (Connected()) {
        net::PacketWriter w;
        w.Put(m_id);
        w.Put(id);
        w.PutText(spec ? spec->Text() : std::string{});
        SendAll(Type::Object, w);
    }
}

void Multiplayer::SendHour(f32 hour) {
    if (Hosting()) {
        net::PacketWriter w;
        w.Put(hour);
        SendAll(Type::Hour, w);
    }
}

} // namespace nova
