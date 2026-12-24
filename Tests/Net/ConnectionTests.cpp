#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <limits>
#include <thread>

#include "Net/Connection.h"
#include "Net/Packet.h"

using namespace nova;
using namespace nova::net;

namespace {

// Only this computer can connect: Windows does not ask whether that is allowed.
struct Pair {
    std::unique_ptr<Listener> listener;
    std::unique_ptr<Connection> client, server;
    Pair() {
        auto l = Listener::Create(0, true);
        REQUIRE(l);
        listener = std::move(*l);
        auto c = Connection::Connect("localhost", listener->Port());
        REQUIRE(c);
        client = std::move(*c);
        REQUIRE(Until([&] {
            if (!server) {
                server = listener->Accept();
            }
            return server && client->GetState() == Connection::State::Open;
        }));
    }
    template <class Fn>
    bool Until(Fn&& done) {
        for (int i = 0; i < 3000; ++i) {
            client->Poll();
            if (server) {
                server->Poll();
            }
            if (done()) {
                return true;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return false;
    }
};

} // namespace

TEST_CASE("What a packet writer puts, a reader gets", "[net]") {
    PacketWriter w;
    w.Put(u8{7});
    w.Put(-123456);
    w.Put(2.5f);
    w.PutText("hello");
    PacketReader r(w.Bytes());
    CHECK(r.Get<u8>() == 7);
    CHECK(r.Get<i32>() == -123456);
    CHECK(r.Get<f32>() == 2.5f);
    CHECK(r.GetText(10) == "hello");
    CHECK(r.Complete());
}

TEST_CASE("A packet reader survives nonsense", "[net]") {
    PacketWriter w;
    w.PutText("too long for what is asked");
    PacketReader text(w.Bytes());
    CHECK(text.GetText(5).empty());
    CHECK_FALSE(text.Ok());

    PacketReader shortOne(std::span(w.Bytes()).first(3));
    CHECK(shortOne.GetText(100).empty());
    CHECK(shortOne.Get<u64>() == 0);
    CHECK_FALSE(shortOne.Ok());

    PacketWriter bad;
    bad.Put(std::numeric_limits<f32>::quiet_NaN());
    bad.Put(1.0f);
    PacketReader numbers(bad.Bytes());
    CHECK(numbers.Get<f32>() == 0.0f);
    CHECK_FALSE(numbers.Ok());
}

TEST_CASE("Messages arrive whole and in order, both ways", "[net]") {
    Pair p;
    std::vector<u8> large(700'000);
    for (size_t i = 0; i < large.size(); ++i) {
        large[i] = static_cast<u8>(i * 31 >> 3);
    }
    p.client->Send(1, {});
    p.client->Send(2, large);
    for (u8 i = 0; i < 50; ++i) {
        p.client->Send(3, std::span(&i, 1));
    }
    p.server->Send(9, std::span(large).first(10));

    std::vector<Message> got;
    REQUIRE(p.Until([&] {
        while (auto m = p.server->Receive()) {
            got.push_back(std::move(*m));
        }
        return got.size() == 52;
    }));
    CHECK((got[0].type == 1 && got[0].body.empty()));
    CHECK((got[1].type == 2 && got[1].body == large));
    for (u8 i = 0; i < 50; ++i) {
        CHECK((got[2u + i].type == 3 && got[2u + i].body == std::vector<u8>{i}));
    }
    std::optional<Message> back;
    REQUIRE(p.Until([&] { return (back = p.client->Receive()).has_value(); }));
    CHECK((back->type == 9 && back->body.size() == 10));
}

TEST_CASE("The last words before leaving still arrive", "[net]") {
    Pair p;
    p.server->Send(4, std::vector<u8>(100'000, u8{1}));
    p.server->Close();
    REQUIRE(p.Until([&] { return p.client->GetState() == Connection::State::Closed; }));
    const auto last = p.client->Receive();
    REQUIRE(last);
    CHECK(last->body.size() == 100'000);
    CHECK_FALSE(p.client->Reason().empty());
}

TEST_CASE("Nobody there and wrong addresses are said so", "[net]") {
    CHECK_FALSE(Connection::Connect("not an address", 1234));
    u16 port = 0;
    {
        auto l = Listener::Create(0, true);
        REQUIRE(l);
        port = (*l)->Port();
        CHECK_FALSE(Listener::Create(port, true)); // taken
    }
    auto c = Connection::Connect("127.0.0.1", port);
    REQUIRE(c);
    for (int i = 0; i < 5000 && (*c)->GetState() == Connection::State::Connecting; ++i) {
        (*c)->Poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK((*c)->GetState() == Connection::State::Closed);
    CHECK_FALSE((*c)->Reason().empty());
}
