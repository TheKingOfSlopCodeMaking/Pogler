#pragma once

#include <filesystem>

namespace nova {

// Directory containing the running executable. Runtime data (shaders, logs) is resolved
// against this, never against the current working directory, so the engine behaves the
// same whether started from Explorer, a terminal or a debugger.
std::filesystem::path ExecutableDirectory();

} // namespace nova
