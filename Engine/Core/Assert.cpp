#include "Core/Assert.h"

#include <cstdlib>

#include "Core/Log.h"

#if defined(_WIN32)
#include <Windows.h>
#endif

namespace nova {
namespace {

[[noreturn]] void BreakAndAbort() {
    log::Engine().flush();
#if defined(_WIN32)
    if (IsDebuggerPresent()) {
        __debugbreak();
    }
#endif
    std::abort();
}

} // namespace

void Fatal(std::string_view message, std::source_location location) {
    NOVA_LOG_CRITICAL("FATAL: {} ({}:{} in {})", message, location.file_name(), location.line(),
                      location.function_name());
    BreakAndAbort();
}

namespace detail {

void AssertionFailed(const char* expression, const char* message, std::source_location location) {
    NOVA_LOG_CRITICAL("Assertion failed: ({}){}{} ({}:{} in {})", expression, message ? " - " : "",
                      message ? message : "", location.file_name(), location.line(), location.function_name());
    BreakAndAbort();
}

} // namespace detail
} // namespace nova
