#pragma once

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "Core/Error.h"
#include "Core/Types.h"

namespace nova::net {

constexpr size_t kMaxMessageBytes = 1024 * 1024;

struct Message {
    u8 type = 0;
    std::vector<u8> body;
};

// Messages to and from another game over TCP: in order, each whole or not at all. Nothing here waits;
// Poll() moves what can be moved. One thread at a time.
class Connection {
public:
    enum class State : u8 { Connecting, Open, Closed };

    // `address`: IPv4 like 192.168.1.20, or localhost.
    static Result<std::unique_ptr<Connection>> Connect(const std::string& address, u16 port);
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    void Send(u8 type, std::span<const u8> body); // goes out with the next Poll()
    void Poll();
    [[nodiscard]] std::optional<Message> Receive();
    // Closes once all that was sent is out, or right away.
    void Close(bool sendRest = true);

    [[nodiscard]] State GetState() const;
    [[nodiscard]] const std::string& Reason() const;  // why it closed; empty if this side closed it
    [[nodiscard]] const std::string& Address() const; // of the other side
    [[nodiscard]] size_t Waiting() const;             // bytes to be sent that the network did not take yet

private:
    friend class Listener;
    struct Impl;
    explicit Connection(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

// Waits for others to connect.
class Listener {
public:
    // Port 0: any that is free. `thisComputerOnly`: nobody else can connect (and Windows does not ask).
    static Result<std::unique_ptr<Listener>> Create(u16 port, bool thisComputerOnly);
    ~Listener();
    Listener(const Listener&) = delete;
    Listener& operator=(const Listener&) = delete;

    [[nodiscard]] std::unique_ptr<Connection> Accept(); // null if nobody is there
    [[nodiscard]] u16 Port() const;

private:
    struct Impl;
    explicit Listener(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> m_impl;
};

// The IPv4 addresses under which others in the same network reach this computer.
[[nodiscard]] std::vector<std::string> LocalAddresses();

} // namespace nova::net
