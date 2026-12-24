#pragma once

#include <source_location>
#include <string_view>

namespace nova {

// Logs the message, flushes the log, breaks into an attached debugger and aborts.
// For unrecoverable states (device lost, out of memory in a required allocation, ...).
[[noreturn]] void Fatal(std::string_view message, std::source_location location = std::source_location::current());

namespace detail {
[[noreturn]] void AssertionFailed(const char* expression, const char* message, std::source_location location);
} // namespace detail

} // namespace nova

// NOVA_ASSERT: checks a programmer invariant in Debug and development builds; compiled out
// (but still type-checked, so no unused-variable warnings) in Release.
#if NOVA_ENABLE_ASSERTS
#define NOVA_ASSERT(expr)                                                                          \
    do {                                                                                           \
        if (!(expr)) [[unlikely]] {                                                                \
            ::nova::detail::AssertionFailed(#expr, nullptr, std::source_location::current());      \
        }                                                                                          \
    } while (false)
#define NOVA_ASSERT_MSG(expr, msg)                                                                 \
    do {                                                                                           \
        if (!(expr)) [[unlikely]] {                                                                \
            ::nova::detail::AssertionFailed(#expr, (msg), std::source_location::current());        \
        }                                                                                          \
    } while (false)
#else
#define NOVA_ASSERT(expr)                                                                          \
    do {                                                                                           \
        (void)sizeof(expr);                                                                        \
    } while (false)
#define NOVA_ASSERT_MSG(expr, msg)                                                                 \
    do {                                                                                           \
        (void)sizeof(expr);                                                                        \
    } while (false)
#endif

// NOVA_VERIFY: like NOVA_ASSERT_MSG but active in every build configuration.
#define NOVA_VERIFY(expr, msg)                                                                     \
    do {                                                                                           \
        if (!(expr)) [[unlikely]] {                                                                \
            ::nova::detail::AssertionFailed(#expr, (msg), std::source_location::current());        \
        }                                                                                          \
    } while (false)
