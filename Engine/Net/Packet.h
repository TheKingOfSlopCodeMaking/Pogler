#pragma once

#include <algorithm>
#include <bit>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "Core/Types.h"

namespace nova::net {

// Little-endian values one after the other; what a message between two games consists of.
class PacketWriter {
public:
    template <class T>
        requires(std::is_arithmetic_v<T> || std::is_enum_v<T>)
    void Put(T value) {
        static_assert(std::endian::native == std::endian::little);
        const size_t at = m_bytes.size();
        m_bytes.resize(at + sizeof(T));
        std::memcpy(m_bytes.data() + at, &value, sizeof(T));
    }
    void PutText(std::string_view text) { // at most 64 KiB
        text = text.substr(0, 0xFFFF);
        Put(static_cast<u16>(text.size()));
        PutBytes({reinterpret_cast<const u8*>(text.data()), text.size()});
    }
    void PutBytes(std::span<const u8> bytes) { m_bytes.insert(m_bytes.end(), bytes.begin(), bytes.end()); }
    [[nodiscard]] const std::vector<u8>& Bytes() const { return m_bytes; }
    [[nodiscard]] size_t Size() const { return m_bytes.size(); }

private:
    std::vector<u8> m_bytes;
};

// Reads such a message. The other side may send anything: past the end everything is zero and Ok() is
// false from then on, so a message is read to its end first and believed only if it was all there.
class PacketReader {
public:
    explicit PacketReader(std::span<const u8> bytes) : m_rest(bytes) {}

    template <class T>
        requires(std::is_arithmetic_v<T> && !std::is_same_v<T, bool>)
    [[nodiscard]] T Get() {
        T value{};
        if (Take(sizeof(T))) {
            std::memcpy(&value, m_taken.data(), sizeof(T));
        }
        if constexpr (std::is_floating_point_v<T>) {
            if (!(value > -1e9 && value < 1e9)) { // not a number, or nothing in this world
                m_ok = false;
                return T{};
            }
        }
        return value;
    }
    [[nodiscard]] bool GetBool() { return Get<u8>() != 0; }
    [[nodiscard]] std::string GetText(size_t longest) {
        const size_t length = Get<u16>();
        if (length > longest || !Take(length)) {
            m_ok = false;
            return {};
        }
        return {reinterpret_cast<const char*>(m_taken.data()), m_taken.size()};
    }
    [[nodiscard]] std::span<const u8> GetBytes(size_t count) { return Take(count) ? m_taken : std::span<const u8>{}; }
    [[nodiscard]] size_t Left() const { return m_rest.size(); }
    [[nodiscard]] bool Ok() const { return m_ok; }
    [[nodiscard]] bool Complete() const { return m_ok && m_rest.empty(); }

private:
    bool Take(size_t count) {
        if (!m_ok || count > m_rest.size()) {
            m_ok = false;
            return false;
        }
        m_taken = m_rest.first(count);
        m_rest = m_rest.subspan(count);
        return true;
    }
    std::span<const u8> m_rest, m_taken;
    bool m_ok = true;
};

} // namespace nova::net
