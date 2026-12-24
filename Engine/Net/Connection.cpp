#include "Net/Connection.h"

#include <algorithm>
#include <utility>
#include <WinSock2.h>
#include <WS2tcpip.h>

#include <array>
#include <cstring>
#include <deque>
#include <format>

namespace nova::net {
namespace {

constexpr size_t kHeaderBytes = 5;                       // u32 length of type and body, u8 type
constexpr size_t kMaxWaitingBytes = 64ull * 1024 * 1024; // the other side takes nothing any more

// Winsock counts how often it was started.
struct Winsock {
    Winsock() {
        WSADATA data;
        ok = WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }
    ~Winsock() {
        if (ok) {
            WSACleanup();
        }
    }
    bool ok = false;
};
bool Ready() {
    static const Winsock winsock;
    return winsock.ok;
}

struct Socket {
    SOCKET handle = INVALID_SOCKET;
    Socket() = default;
    explicit Socket(SOCKET s) : handle(s) {}
    Socket(Socket&& o) noexcept : handle(std::exchange(o.handle, INVALID_SOCKET)) {}
    Socket& operator=(Socket&& o) noexcept {
        std::swap(handle, o.handle);
        return *this;
    }
    ~Socket() {
        if (handle != INVALID_SOCKET) {
            closesocket(handle);
        }
    }
    [[nodiscard]] bool Valid() const { return handle != INVALID_SOCKET; }
};

std::string Explain(int code) {
    switch (code) {
    case WSAECONNREFUSED: return "nobody is hosting there";
    case WSAETIMEDOUT: return "no answer";
    case WSAEHOSTUNREACH:
    case WSAENETUNREACH: return "that address cannot be reached";
    case WSAECONNRESET:
    case WSAECONNABORTED: return "the connection broke";
    case WSAEADDRINUSE: return "the port is already in use";
    default: return std::format("network error {}", code);
    }
}

bool MakeNonBlocking(SOCKET s) {
    u_long on = 1;
    const BOOL noDelay = TRUE; // small messages at once
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&noDelay), sizeof(noDelay));
    return ioctlsocket(s, FIONBIO, &on) == 0;
}

std::string TextOf(const sockaddr_in& a) {
    std::array<char, INET_ADDRSTRLEN> text{};
    return inet_ntop(AF_INET, &a.sin_addr, text.data(), text.size()) ? text.data() : "?";
}

} // namespace

struct Connection::Impl {
    Socket socket;
    State state = State::Connecting;
    std::string reason, address;
    std::vector<u8> out, in;
    size_t sent = 0; // of `out`
    bool closing = false;
    std::deque<Message> received;

    void Fail(std::string why) {
        state = State::Closed;
        reason = std::move(why);
        socket = Socket{};
    }
    void SendWaiting() {
        while (sent < out.size()) {
            const int n = send(socket.handle, reinterpret_cast<const char*>(out.data() + sent),
                               static_cast<int>(std::min<size_t>(out.size() - sent, 256 * 1024)), 0);
            if (n == SOCKET_ERROR) {
                if (const int code = WSAGetLastError(); code != WSAEWOULDBLOCK) {
                    Fail(Explain(code));
                }
                break;
            }
            sent += static_cast<size_t>(n);
        }
        if (sent == out.size()) {
            out.clear();
            sent = 0;
        } else if (sent > 1024 * 1024) {
            out.erase(out.begin(), out.begin() + static_cast<std::ptrdiff_t>(sent));
            sent = 0;
        }
    }
    void ReceiveWaiting() {
        // Not everything at once if the other side sends without end.
        std::array<u8, 64 * 1024> part;
        for (int i = 0; i < 32; ++i) {
            const int n = recv(socket.handle, reinterpret_cast<char*>(part.data()), static_cast<int>(part.size()), 0);
            if (n == 0) {
                TakeMessages();
                Fail("the other side left");
                return;
            }
            if (n == SOCKET_ERROR) {
                if (const int code = WSAGetLastError(); code != WSAEWOULDBLOCK) {
                    TakeMessages();
                    Fail(Explain(code));
                    return;
                }
                break;
            }
            in.insert(in.end(), part.begin(), part.begin() + n);
        }
        TakeMessages();
    }
    void TakeMessages() {
        size_t at = 0;
        while (in.size() - at >= kHeaderBytes) {
            u32 length = 0;
            std::memcpy(&length, in.data() + at, sizeof(length));
            if (length == 0 || length > kMaxMessageBytes + 1) {
                Fail("the other side is not this game");
                return;
            }
            if (in.size() - at < sizeof(length) + length) {
                break;
            }
            const auto body = in.begin() + static_cast<std::ptrdiff_t>(at + kHeaderBytes);
            received.push_back({in[at + sizeof(length)], std::vector<u8>(body, body + static_cast<std::ptrdiff_t>(length - 1))});
            at += sizeof(length) + length;
        }
        in.erase(in.begin(), in.begin() + static_cast<std::ptrdiff_t>(at));
    }
};

Connection::Connection(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
Connection::~Connection() = default;

Result<std::unique_ptr<Connection>> Connection::Connect(const std::string& address, u16 port) {
    if (!Ready()) {
        return std::unexpected(Error{"Windows networking is not available"});
    }
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    if (inet_pton(AF_INET, address == "localhost" ? "127.0.0.1" : address.c_str(), &to.sin_addr) != 1) {
        return std::unexpected(Error{std::format("'{}' is not an address like 192.168.1.20", address)});
    }
    auto impl = std::make_unique<Impl>();
    impl->socket = Socket(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    impl->address = TextOf(to);
    if (!impl->socket.Valid() || !MakeNonBlocking(impl->socket.handle)) {
        return std::unexpected(Error{Explain(WSAGetLastError())});
    }
    if (connect(impl->socket.handle, reinterpret_cast<const sockaddr*>(&to), sizeof(to)) == SOCKET_ERROR) {
        if (const int code = WSAGetLastError(); code != WSAEWOULDBLOCK) {
            return std::unexpected(Error{Explain(code)});
        }
    }
    return std::unique_ptr<Connection>(new Connection(std::move(impl)));
}

void Connection::Send(u8 type, std::span<const u8> body) {
    Impl& s = *m_impl;
    if (s.state == State::Closed || s.closing) {
        return;
    }
    if (body.size() > kMaxMessageBytes || s.out.size() - s.sent > kMaxWaitingBytes) {
        s.Fail(body.size() > kMaxMessageBytes ? "a message was too long" : "the other side does not keep up");
        return;
    }
    const u32 length = static_cast<u32>(body.size() + 1);
    const size_t at = s.out.size();
    s.out.resize(at + kHeaderBytes);
    std::memcpy(s.out.data() + at, &length, sizeof(length));
    s.out[at + sizeof(length)] = type;
    s.out.insert(s.out.end(), body.begin(), body.end());
}

void Connection::Poll() {
    Impl& s = *m_impl;
    if (s.state == State::Connecting) {
        fd_set writable, failed;
        FD_ZERO(&writable);
        FD_ZERO(&failed);
        FD_SET(s.socket.handle, &writable);
        FD_SET(s.socket.handle, &failed);
        const timeval now{0, 0};
        if (select(0, nullptr, &writable, &failed, &now) == SOCKET_ERROR) {
            s.Fail(Explain(WSAGetLastError()));
        } else if (FD_ISSET(s.socket.handle, &failed)) {
            int code = 0, size = sizeof(code);
            getsockopt(s.socket.handle, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&code), &size);
            s.Fail(Explain(code));
        } else if (FD_ISSET(s.socket.handle, &writable)) {
            s.state = State::Open;
        }
    }
    if (s.state == State::Open) {
        s.SendWaiting();
    }
    if (s.state == State::Open) {
        s.ReceiveWaiting();
    }
    if (s.state == State::Open && s.closing && s.out.empty()) {
        shutdown(s.socket.handle, SD_SEND);
        s.Fail({});
    }
}

std::optional<Message> Connection::Receive() {
    if (m_impl->received.empty()) {
        return std::nullopt;
    }
    Message message = std::move(m_impl->received.front());
    m_impl->received.pop_front();
    return message;
}

void Connection::Close(bool sendRest) {
    if (sendRest && m_impl->state == State::Open) {
        m_impl->closing = true;
        Poll();
    } else if (m_impl->state != State::Closed) {
        m_impl->Fail({});
    }
}

Connection::State Connection::GetState() const { return m_impl->state; }
const std::string& Connection::Reason() const { return m_impl->reason; }
const std::string& Connection::Address() const { return m_impl->address; }
size_t Connection::Waiting() const { return m_impl->out.size() - m_impl->sent; }

struct Listener::Impl {
    Socket socket;
    u16 port = 0;
};

Listener::Listener(std::unique_ptr<Impl> impl) : m_impl(std::move(impl)) {}
Listener::~Listener() = default;

Result<std::unique_ptr<Listener>> Listener::Create(u16 port, bool thisComputerOnly) {
    if (!Ready()) {
        return std::unexpected(Error{"Windows networking is not available"});
    }
    auto impl = std::make_unique<Impl>();
    impl->socket = Socket(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
    const BOOL exclusive = TRUE; // no other program may take the port over
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_port = htons(port);
    at.sin_addr.s_addr = htonl(thisComputerOnly ? INADDR_LOOPBACK : INADDR_ANY);
    int size = sizeof(at);
    if (!impl->socket.Valid() || !MakeNonBlocking(impl->socket.handle) ||
        setsockopt(impl->socket.handle, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&exclusive), sizeof(exclusive)) ==
            SOCKET_ERROR ||
        bind(impl->socket.handle, reinterpret_cast<const sockaddr*>(&at), sizeof(at)) == SOCKET_ERROR ||
        listen(impl->socket.handle, 8) == SOCKET_ERROR ||
        getsockname(impl->socket.handle, reinterpret_cast<sockaddr*>(&at), &size) == SOCKET_ERROR) {
        return std::unexpected(Error{Explain(WSAGetLastError())});
    }
    impl->port = ntohs(at.sin_port);
    return std::unique_ptr<Listener>(new Listener(std::move(impl)));
}

std::unique_ptr<Connection> Listener::Accept() {
    sockaddr_in from{};
    int size = sizeof(from);
    Socket s(accept(m_impl->socket.handle, reinterpret_cast<sockaddr*>(&from), &size));
    if (!s.Valid() || !MakeNonBlocking(s.handle)) {
        return nullptr;
    }
    auto impl = std::make_unique<Connection::Impl>();
    impl->socket = std::move(s);
    impl->state = Connection::State::Open;
    impl->address = TextOf(from);
    return std::unique_ptr<Connection>(new Connection(std::move(impl)));
}

u16 Listener::Port() const { return m_impl->port; }

std::vector<std::string> LocalAddresses() {
    std::vector<std::string> found;
    std::array<char, 256> name{};
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* list = nullptr;
    if (!Ready() || gethostname(name.data(), static_cast<int>(name.size()) - 1) != 0 || getaddrinfo(name.data(), nullptr, &hints, &list) != 0) {
        return found;
    }
    for (const addrinfo* a = list; a; a = a->ai_next) {
        sockaddr_in address{};
        std::memcpy(&address, a->ai_addr, std::min<size_t>(a->ai_addrlen, sizeof(address)));
        found.push_back(TextOf(address));
    }
    freeaddrinfo(list);
    return found;
}

} // namespace nova::net
