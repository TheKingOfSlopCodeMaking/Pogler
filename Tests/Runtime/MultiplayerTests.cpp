#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <functional>
#include <thread>

#include "Runtime/Multiplayer.h"
#include "Runtime/RemotePlayers.h"

using namespace nova;

namespace {

// One game without a window. Material ids differ from game to game: `extra` materials come first.
struct Game {
    voxel::VoxelWorld world;
    voxel::MaterialRegistry materials = voxel::MaterialRegistry::CreateDefault();
    voxel::MaterialId red = 0;
    std::vector<std::string> said;
    std::vector<Blow> blows;
    std::vector<RocketShot> shots;
    std::vector<std::pair<PlayerId, PlayerState>> states;
    std::vector<std::pair<ObjectId, std::optional<ObjectSpec>>> changes;
    std::vector<std::pair<ObjectId, ObjectSpec>> objects;
    std::string list = "NOVA-OBJECTS 1\n";
    f32 hour = 12.0f;
    PlayerId in = 0;
    int left = 0;
    std::vector<PlayerId> gone;
    std::unique_ptr<Multiplayer> net;

    explicit Game(int extra = 0) {
        for (int i = 0; i < extra; ++i) {
            REQUIRE(materials.Register({.name = "extra " + std::to_string(i)}));
        }
        red = *materials.Register({.name = "car red"});
        Multiplayer::Handler on;
        on.say = [this](std::string text, Chat::Tone) { said.push_back(std::move(text)); };
        on.joined = [this](PlayerId id) { in = id; };
        on.left = [this] { ++left; };
        on.gone = [this](PlayerId id) { gone.push_back(id); };
        on.state = [this](PlayerId id, const PlayerState& s) { states.emplace_back(id, s); };
        on.blow = [this](PlayerId, const Blow& b) { blows.push_back(b); };
        on.shot = [this](PlayerId, const RocketShot& s) { shots.push_back(s); };
        on.object = [this](ObjectId id, const std::optional<ObjectSpec>& s) { changes.emplace_back(id, s); };
        on.objects = [this](std::vector<std::pair<ObjectId, ObjectSpec>> l) { objects = std::move(l); };
        on.listObjects = [this] { return list; };
        on.hour = [this] { return hour; };
        on.setHour = [this](f32 h) { hour = h; };
        on.chunk = [this](voxel::ChunkCoord c, std::shared_ptr<voxel::Chunk> chunk) { world.ReplaceChunk(c, std::move(chunk)); };
        net = std::make_unique<Multiplayer>(world, materials, std::move(on));
    }
    [[nodiscard]] bool Heard(std::string_view text) const {
        return std::ranges::any_of(said, [&](const std::string& s) { return s.find(text) != std::string::npos; });
    }
};

bool Until(std::initializer_list<Game*> games, const std::function<bool()>& done, int tries = 1500, f64 step = 0.02) {
    for (int i = 0; i < tries; ++i) {
        for (Game* g : games) {
            g->net->Update(step);
        }
        if (done()) {
            return true;
        }
        if (i % 8 == 7) { // the sleep is up to 15 ms long
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
    }
    return false;
}

constexpr u64 kScene = 42;
// Only this computer can connect: Windows does not ask whether that is allowed.
void Connect(Game& host, Game& client) {
    if (!host.net->Active()) {
        REQUIRE(host.net->Host(0, true, kScene));
    }
    REQUIRE(client.net->Join("localhost", host.net->Port(), kScene));
    REQUIRE(Until({&host, &client}, [&] { return client.in != 0; }));
}

} // namespace

TEST_CASE("Players meet, talk and leave", "[multiplayer]") {
    Game host, a, b;
    host.net->SetName("Anna");
    host.list += "7 model bench 1 2 3 0 0 0\n";
    host.hour = 21.5f;
    a.net->SetName("Bence");
    Connect(host, a);
    CHECK(a.in == 2);
    CHECK(a.net->NameOf(1) == "Anna");
    CHECK(host.net->NameOf(2) == "Bence");
    CHECK(a.hour == 21.5f);
    Connect(host, b);
    CHECK(b.net->Name() == "Player 3");
    REQUIRE(Until({&host, &a, &b}, [&] { return a.net->Players().size() == 2; }));

    b.net->SendTalk("szia");
    CHECK(Until({&host, &a, &b}, [&] { return host.Heard("Player 3: szia") && a.Heard("Player 3: szia"); }));
    CHECK_FALSE(b.Heard("szia")); // not back to the one who said it

    b.net->Leave();
    CHECK(b.left == 1);
    CHECK(Until({&host, &a}, [&] { return host.Heard("Player 3 left") && a.Heard("Player 3 left"); }));
    CHECK(a.gone == std::vector<PlayerId>{3});
    host.net->Leave();
    CHECK(Until({&a}, [&] { return a.left == 1; }));
    CHECK(a.Heard("Disconnected"));
}

TEST_CASE("Only games in the same scene play together", "[multiplayer]") {
    Game host, client;
    REQUIRE(host.net->Host(0, true, kScene));
    REQUIRE(client.net->Join("localhost", host.net->Port(), kScene + 1));
    CHECK(Until({&host, &client}, [&] { return client.Heard("different scene"); }));
    CHECK_FALSE(client.net->Active());
    CHECK(host.net->Players().empty());
}

TEST_CASE("What one player does arrives at all others", "[multiplayer]") {
    Game host, a, b;
    Connect(host, a);
    Connect(host, b);
    Blow blast{.kind = destruction::DestructionKind::Explosion, .center = {10.5, -3.25, 1000.0}, .radius = 60.0f, .power = 0.9f};
    blast.strike = voxel::VoxelSpacePoint{0.0, 2.0, 0.0};
    a.net->SendBlow(blast);
    Blow crash;
    crash.kind = destruction::DestructionKind::Impact;
    crash.voxels = {{5, -6, 7}, {-20, 40, 7}};
    crash.motion = {1.0f, 2.0f, 3.0f};
    a.net->SendBlow(crash);
    a.net->SendShot({{1.0, 2.0, 3.0}, {0.0, 0.0, -5.0}});
    ObjectSpec bench;
    bench.model = "bench";
    a.net->SendObject(99, bench);
    a.net->SendObject(99, std::nullopt);
    PlayerState state;
    state.hips = {1.0f, 2.0f, 3.0f};
    state.action.kind = HeroAction::Kind::Swim;
    state.car.emplace().lost[2] = true;
    a.net->SendState(state);
    for (Game* g : {&host, &b}) {
        REQUIRE(Until({&host, &a, &b}, [&] { return g->blows.size() == 2 && g->shots.size() == 1 && g->changes.size() == 2 && !g->states.empty(); }));
        CHECK(g->blows[0].center == blast.center);
        CHECK(g->blows[0].radius == 60.0f);
        REQUIRE(g->blows[0].strike);
        CHECK((*g->blows[0].strike)[1] == Catch::Approx(1.0));
        CHECK(g->blows[1].voxels == crash.voxels);
        CHECK(g->blows[1].motion == crash.motion);
        CHECK(g->shots[0].direction[2] == Catch::Approx(-1.0));
        CHECK(g->changes[0].second == bench);
        CHECK_FALSE(g->changes[1].second);
        CHECK(g->states[0].first == 2);
        CHECK(g->states[0].second.hips.z == 3.0f);
        CHECK(g->states[0].second.action.kind == HeroAction::Kind::Swim);
        REQUIRE(g->states[0].second.car);
        CHECK(g->states[0].second.car->lost[2]);
    }
    CHECK(a.blows.empty());
}

TEST_CASE("The host's world replaces what differs, whatever the material ids are", "[multiplayer]") {
    Game host(0), client(5);
    REQUIRE(host.red != client.red);
    const auto stone = voxel::Voxel{voxel::materials::Stone};
    for (Game* g : {&host, &client}) { // the same scene
        g->world.SetVoxel({1, 1, 1}, stone);
    }
    host.world.SetVoxel({40, 1, 1}, voxel::Voxel{host.red}); // before anyone joined
    client.world.SetVoxel({200, 5, 5}, stone);               // only here
    Connect(host, client);
    const auto same = [&] {
        return client.world.GetVoxel({40, 1, 1}).material == client.red && client.world.GetVoxel({200, 5, 5}).material == voxel::kAirMaterial;
    };
    CHECK(Until({&host, &client}, same));
    CHECK(client.world.GetVoxel({1, 1, 1}).material == voxel::materials::Stone);
    // Later on, too.
    host.world.SetVoxel({-7, -7, -7}, stone);
    CHECK(Until({&host, &client}, [&] { return client.world.GetVoxel({-7, -7, -7}).material == voxel::materials::Stone; }));
    CHECK(host.world.GetVoxel({200, 5, 5}).material == voxel::kAirMaterial);
    // And then there is peace.
    const u64 sent = host.net->GetStats().chunksSent;
    CHECK_FALSE(Until({&host, &client}, [] { return false; }, 400));
    CHECK(host.net->GetStats().chunksSent == sent);
}

TEST_CASE("Chunks travel as they are, broken ones are refused", "[multiplayer]") {
    Game from(0), to(3);
    voxel::VoxelWorld& w = from.world;
    for (i32 i = 0; i < 32; ++i) {
        w.SetVoxel({i, (i * 7) % 32, (i * 13) % 32}, voxel::Voxel{i % 2 ? from.red : voxel::materials::Brick});
    }
    net::PacketWriter out;
    WriteChunk(out, w.FindChunk({0, 0, 0}), from.materials);
    net::PacketReader in(out.Bytes());
    const auto chunk = ReadChunk(in, to.materials);
    REQUIRE(chunk);
    CHECK(in.Complete());
    CHECK(ContentHash(chunk->get(), to.materials) == ContentHash(w.FindChunk({0, 0, 0}), from.materials));

    for (size_t cut = 0; cut < out.Size(); cut += 3) {
        net::PacketReader shorter(std::span(out.Bytes()).first(cut));
        CHECK_FALSE(ReadChunk(shorter, to.materials));
    }
    net::PacketReader stranger(out.Bytes());
    const auto plain = voxel::MaterialRegistry::CreateDefault(); // has no "car red"
    CHECK_FALSE(ReadChunk(stranger, plain));
}

TEST_CASE("Nonsense from the network does no harm", "[multiplayer]") {
    Game host;
    REQUIRE(host.net->Host(0, true, kScene));
    auto connected = net::Connection::Connect("localhost", host.net->Port());
    REQUIRE(connected);
    net::Connection& stranger = **connected;
    u32 random = 12345;
    for (int i = 0; i < 400; ++i) {
        std::vector<u8> body(random % 90);
        for (u8& byte : body) {
            random = random * 1664525u + 1013904223u;
            byte = static_cast<u8>(random >> 24);
        }
        random = random * 1664525u + 1013904223u;
        stranger.Send(static_cast<u8>(random >> 28), body);
    }
    for (int i = 0; i < 100; ++i) {
        stranger.Poll();
        host.net->Update(0.01);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(host.net->Players().empty());
    CHECK(host.blows.empty());
    CHECK(host.changes.empty());
    CHECK(host.net->Hosting());
}

TEST_CASE("Other players move smoothly between two states", "[multiplayer]") {
    StateBuffer buffer;
    CHECK_FALSE(buffer.At(0.0));
    PlayerState s;
    s.action.stride = 3.0f;
    buffer.Add(1.0, s);
    s.hips.x = 1.0f;
    s.action.stride = -3.0f; // over the half turn
    buffer.Add(1.1, s);
    const auto half = buffer.At(1.05 + StateBuffer::kDelaySeconds);
    REQUIRE(half);
    CHECK(half->hips.x == Catch::Approx(0.5f).margin(0.01));
    CHECK(std::abs(half->action.stride) > 3.0f);
    CHECK(buffer.At(9.0)->hips.x == 1.0f); // stays where it was last
    s.hips.x = 80.0f; // put somewhere else: no flight across the land
    buffer.Add(1.2, s);
    CHECK(buffer.At(1.15 + StateBuffer::kDelaySeconds)->hips.x == 1.0f);
}
