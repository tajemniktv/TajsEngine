#include "engine/core/log.h"

#include <atomic>
#include <chrono>
#include <fstream>
#include <mutex>

namespace tajs::core {
namespace {

struct LogSink {
    std::mutex mutex;
    std::ofstream stream;
};

std::atomic<LogLevel> minimum_level = LogLevel::Off;

LogSink &sink() {
    static LogSink active;
    return active;
}

constexpr std::string_view level_name(LogLevel level) {
    switch (level) {
        case LogLevel::Debug: return "DEBUG";
        case LogLevel::Info: return "INFO";
        case LogLevel::Warning: return "WARN";
        case LogLevel::Error: return "ERROR";
        case LogLevel::Off: return "OFF";
    }
    return "UNKNOWN";
}

} // namespace

bool open_log(const std::filesystem::path &path, LogLevel minimum) noexcept {
    try {
        auto &active = sink();
        const std::scoped_lock lock(active.mutex);
        if (const auto parent = path.parent_path(); !parent.empty()) {
            std::filesystem::create_directories(parent);
        }
        std::ofstream stream(path, std::ios::binary | std::ios::app);
        if (!stream) {
            return false;
        }
        active.stream = std::move(stream);
        minimum_level.store(minimum, std::memory_order_relaxed);
        return true;
    } catch (...) {
        return false;
    }
}

bool log_enabled(LogLevel level) noexcept {
    return level != LogLevel::Off && level >= minimum_level.load(std::memory_order_relaxed);
}

void log(LogLevel level, std::string_view subsystem, std::string_view message) noexcept {
    if (!log_enabled(level)) {
        return;
    }
    try {
        auto &active = sink();
        const std::scoped_lock lock(active.mutex);
        if (!log_enabled(level)) {
            return;
        }

        const auto time = std::chrono::floor<std::chrono::milliseconds>(std::chrono::system_clock::now());
        const auto prefix = std::format("{:%FT%T}Z [{}] [{}] ", time, level_name(level), subsystem);
        while (true) {
            const auto end = message.find('\n');
            auto line = message.substr(0, end);
            if (line.ends_with('\r')) {
                line.remove_suffix(1);
            }
            active.stream << prefix << line << '\n';
            if (end == std::string_view::npos || end + 1 == message.size()) {
                break;
            }
            message.remove_prefix(end + 1);
        }
        active.stream.flush();
        if (!active.stream) {
            minimum_level.store(LogLevel::Off, std::memory_order_relaxed);
        }
    } catch (...) {
        // Logging remains best-effort if a formatter or sink fails.
    }
}

void log_path(LogLevel level, std::string_view subsystem, std::string_view message,
              const std::filesystem::path &path, std::string_view detail) noexcept {
    if (!log_enabled(level)) {
        return;
    }
    try {
        const auto bytes = path.u8string();
        const std::string_view utf8(reinterpret_cast<const char *>(bytes.data()), bytes.size());
        log(level, subsystem, std::format("{}: {}{}{}", message, utf8, detail.empty() ? "" : " | ", detail));
    } catch (...) {
        log(level, subsystem, message);
    }
}

} // namespace tajs::core
