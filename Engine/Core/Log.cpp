#include "Core/Log.h"

#include <chrono>
#include <cstdio>
#include <memory>
#include <vector>

#include <spdlog/sinks/basic_file_sink.h>
#include <spdlog/sinks/msvc_sink.h>
#include <spdlog/sinks/ringbuffer_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

namespace nova::log {
namespace {

std::shared_ptr<spdlog::logger> g_engineLogger;

} // namespace

std::shared_ptr<spdlog::sinks::ringbuffer_sink_mt> g_recent;

void Initialize(const std::filesystem::path& logFile) {
    if (g_engineLogger) {
        return;
    }

    std::vector<spdlog::sink_ptr> sinks;
    sinks.push_back(std::make_shared<spdlog::sinks::stdout_color_sink_mt>());
    g_recent = std::make_shared<spdlog::sinks::ringbuffer_sink_mt>(512);
    // (The logger's own pattern, set below, applies to this sink too.)
    sinks.push_back(g_recent);
#if defined(_WIN32)
    sinks.push_back(std::make_shared<spdlog::sinks::msvc_sink_mt>());
#endif

    if (!logFile.empty()) {
        try {
            sinks.push_back(std::make_shared<spdlog::sinks::basic_file_sink_mt>(logFile.string(), true));
        } catch (const spdlog::spdlog_ex& ex) {
            // Logging to the console still works; a missing log file is not fatal.
            std::fprintf(stderr, "NOVA: could not open log file '%s': %s\n", logFile.string().c_str(), ex.what());
        }
    }

    g_engineLogger = std::make_shared<spdlog::logger>("NOVA", sinks.begin(), sinks.end());
    g_engineLogger->set_pattern("[%H:%M:%S.%e] [%^%-8l%$] [t%-5t] %v");
#if NOVA_DEBUG
    g_engineLogger->set_level(spdlog::level::debug);
#else
    g_engineLogger->set_level(spdlog::level::info);
#endif
    g_engineLogger->flush_on(spdlog::level::warn);
    spdlog::set_default_logger(g_engineLogger);
    // Periodic flush: the log file is complete up to the last second even if the process hangs
    // or is killed.
    spdlog::flush_every(std::chrono::seconds(1));
}

void Shutdown() {
    if (g_engineLogger) {
        g_engineLogger->flush();
    }
}

std::vector<std::string> RecentLines() {
    return g_recent ? g_recent->last_formatted() : std::vector<std::string>{};
}

spdlog::logger& Engine() {
    return g_engineLogger ? *g_engineLogger : *spdlog::default_logger_raw();
}

} // namespace nova::log
