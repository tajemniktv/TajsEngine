#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace tajs::core
    {
    enum class LogLevel { Debug, Info, Warning, Error, Off };

    struct LogRecord
        {
        std::uint64_t                         sequence;
        std::chrono::system_clock::time_point time;
        LogLevel                              level;
        std::string                           subsystem;
        std::string                           message;
        };

    struct LogHistory
        {
        std::uint64_t           sequence;
        std::vector <LogRecord> records;
        };

    // Hosts choose the destination. Without a sink, engine logging is silent.
    bool                       open_log(const std::filesystem::path & path, LogLevel minimum = LogLevel::Info) noexcept;
    // The in-process history has its own threshold and survives file sink failures.
    void                       enable_log_history(LogLevel minimum = LogLevel::Debug) noexcept;
    std::optional <LogHistory> read_log_history(std::uint64_t last_sequence);
    bool                       log_enabled(LogLevel level) noexcept;
    void                       log(LogLevel level, std::string_view subsystem, std::string_view message) noexcept;
    void                       log_path(
            LogLevel                      level,
            std::string_view              subsystem,
            std::string_view              message,
            const std::filesystem::path & path,
            std::string_view              detail = {}
            ) noexcept;

    template <typename... Args> void log_format(
            LogLevel                     level,
            std::string_view             subsystem,
            std::format_string <Args...> format,
            Args &&...                   args
            ) noexcept
        {
        if (log_enabled(level))
            {
            try
                {
                log(level, subsystem, std::format(format, std::forward <Args>(args)...));
                }
            catch (...)
                {
                // Diagnostics must not fail the operation they describe.
                }
            }
        }
    } // namespace tajs::core
