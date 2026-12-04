#pragma once

#include <filesystem>
#include <format>
#include <string_view>
#include <utility>

namespace tajs::core {

enum class LogLevel { Debug, Info, Warning, Error, Off };

// Hosts choose the destination. Without a sink, engine logging is silent.
bool open_log(const std::filesystem::path &path, LogLevel minimum = LogLevel::Info) noexcept;
bool log_enabled(LogLevel level) noexcept;
void log(LogLevel level, std::string_view subsystem, std::string_view message) noexcept;
void log_path(LogLevel level, std::string_view subsystem, std::string_view message,
              const std::filesystem::path &path, std::string_view detail = {}) noexcept;

template <typename... Args>
void log_format(LogLevel level, std::string_view subsystem, std::format_string<Args...> format, Args &&...args) noexcept {
    if (log_enabled(level)) {
        try {
            log(level, subsystem, std::format(format, std::forward<Args>(args)...));
        } catch (...) {
            // Diagnostics must not fail the operation they describe.
        }
    }
}

} // namespace tajs::core
