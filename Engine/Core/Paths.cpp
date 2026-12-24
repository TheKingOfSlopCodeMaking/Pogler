#include "Core/Paths.h"

#include <string>

#include <Windows.h>

namespace nova {

std::filesystem::path ExecutableDirectory() {
    std::wstring buffer(MAX_PATH, L'\0');
    for (;;) {
        const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
        if (length == 0) {
            return std::filesystem::current_path();
        }
        if (length < buffer.size()) {
            buffer.resize(length);
            return std::filesystem::path(buffer).parent_path();
        }
        // Truncated: path longer than the buffer (long-path aware systems). Grow and retry.
        buffer.resize(buffer.size() * 2);
    }
}

} // namespace nova
