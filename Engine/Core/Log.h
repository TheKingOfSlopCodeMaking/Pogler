#pragma once

#include <filesystem>
#include <string>
#include <vector>

#include <spdlog/spdlog.h>

namespace nova::log {

// Creates the engine logger: colored console, debugger output (OutputDebugString) and,
// when logFile is not empty, a file that is truncated on each run. Safe to call twice.
void Initialize(const std::filesystem::path& logFile);

// Flushes every sink. Logging keeps working afterwards (it is called during shutdown).
void Shutdown();

// The engine logger, or spdlog's default console logger before Initialize() runs.
spdlog::logger& Engine();

// The most recent formatted log lines (up to 512 are kept), oldest first; for the editor console.
std::vector<std::string> RecentLines();

} // namespace nova::log

#define NOVA_LOG_TRACE(...) ::nova::log::Engine().trace(__VA_ARGS__)
#define NOVA_LOG_DEBUG(...) ::nova::log::Engine().debug(__VA_ARGS__)
#define NOVA_LOG_INFO(...) ::nova::log::Engine().info(__VA_ARGS__)
#define NOVA_LOG_WARN(...) ::nova::log::Engine().warn(__VA_ARGS__)
#define NOVA_LOG_ERROR(...) ::nova::log::Engine().error(__VA_ARGS__)
#define NOVA_LOG_CRITICAL(...) ::nova::log::Engine().critical(__VA_ARGS__)
