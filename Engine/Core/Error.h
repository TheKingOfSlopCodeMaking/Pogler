#pragma once

#include <expected>
#include <format>
#include <string>
#include <utility>

namespace nova {

// Recoverable errors travel as values (std::expected), never as exceptions. Invariant
// violations use NOVA_ASSERT / NOVA_VERIFY (Core/Assert.h) instead.
struct Error {
    std::string message;
};

template <class T = void>
using Result = std::expected<T, Error>;

template <class... Args>
[[nodiscard]] std::unexpected<Error> MakeError(std::format_string<Args...> fmt, Args&&... args) {
    return std::unexpected<Error>(Error{std::format(fmt, std::forward<Args>(args)...)});
}

} // namespace nova
