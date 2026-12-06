#include "engine/core/log.h"

#include <atomic>
#include <chrono>
#include <deque>
#include <fstream>
#include <mutex>

namespace tajs::core
    {
    namespace
        {
        struct LogSink
            {
            std::mutex             mutex;
            std::ofstream          stream;
            std::deque <LogRecord> history;
            };

        std::atomic                 file_minimum{LogLevel::Off};
        std::atomic                 history_minimum{LogLevel::Off};
        std::atomic <std::uint64_t> history_sequence = 0U;
        constexpr std::size_t       history_capacity = 2048U;

        LogSink & sink()
            {
            static LogSink active;
            return active;
            }

        constexpr std::string_view level_name(LogLevel const level)
            {
            switch (level)
                {
                case LogLevel::Debug:
                    return "DEBUG";
                case LogLevel::Info:
                    return "INFO";
                case LogLevel::Warning:
                    return "WARN";
                case LogLevel::Error:
                    return "ERROR";
                case LogLevel::Off:
                    return "OFF";
                }
            return "UNKNOWN";
            }

        bool accepts(LogLevel const level, std::atomic <LogLevel> const & minimum)
            {
            return level != LogLevel::Off && level >= minimum . load(std::memory_order_relaxed);
            }

        std::string limited_text(std::string_view const value, std::size_t limit)
            {
            if (value . size() <= limit)
                {
                return std::string(value);
                }
            while (limit > 0U && (static_cast <unsigned>(static_cast <unsigned char>(value[limit])) & 0xC0U) == 0x80U)
                {
                --limit;
                }
            return std::string(value . substr(0U, limit)) + "...";
            }

        void retain(
                LogSink &                                   active,
                std::chrono::system_clock::time_point const time,
                LogLevel const                              level,
                std::string_view const                      subsystem,
                std::string_view const                      message
                ) noexcept
            {
            try
                {
                auto const sequence = history_sequence . load(std::memory_order_relaxed) + 1U;
                active . history . push_back({
                        .sequence  = sequence,
                        .time      = time,
                        .level     = level,
                        .subsystem = limited_text(subsystem, 96U),
                        .message   = limited_text(message, 4096U)
                        });
                if (active . history . size() > history_capacity)
                    {
                    active . history . pop_front();
                    }
                history_sequence . store(sequence, std::memory_order_relaxed);
                }
            catch (...)
                {
                // A full or unavailable history does not interrupt file logging.
                }
            }
        } // namespace

    bool open_log(std::filesystem::path const & path, LogLevel const minimum) noexcept
        {
        try
            {
            auto &                 active = sink();
            std::scoped_lock const lock(active . mutex);
            if (auto const parent = path . parent_path(); !parent . empty())
                {
                static_cast <void>(create_directories(parent));
                }
            std::ofstream stream(path, std::ios::binary | std::ios::app);
            if (!stream)
                {
                return false;
                }
            active . stream = std::move(stream);
            file_minimum . store(minimum, std::memory_order_relaxed);
            return true;
            }
        catch (...)
            {
            return false;
            }
        }

    void enable_log_history(LogLevel const minimum) noexcept
        {
        history_minimum . store(minimum, std::memory_order_relaxed);
        }

    std::optional <LogHistory> read_log_history(std::uint64_t const last_sequence)
        {
        if (history_sequence . load(std::memory_order_relaxed) == last_sequence)
            {
            return std::nullopt;
            }
        auto &                 active = sink();
        std::scoped_lock const lock(active . mutex);
        auto const             sequence = history_sequence . load(std::memory_order_relaxed);
        return LogHistory{
                .sequence = sequence,
                .records  = std::vector(active . history . begin(), active . history . end())
                };
        }

    bool log_enabled(LogLevel const level) noexcept
        {
        return accepts(level, file_minimum) || accepts(level, history_minimum);
        }

    void log(LogLevel const level, std::string_view subsystem, std::string_view message) noexcept
        {
        if (!log_enabled(level))
            {
            return;
            }
        try
            {
            auto &                 active = sink();
            std::scoped_lock const lock(active . mutex);
            auto const             time = std::chrono::floor <std::chrono::milliseconds>(std::chrono::system_clock::now());
            if (accepts(level, history_minimum))
                {
                retain(active, time, level, subsystem, message);
                }
            if (!accepts(level, file_minimum))
                {
                return;
                }
            auto const prefix = std::format("{:%FT%T}Z [{}] [{}] ", time, level_name(level), subsystem);
            while (true)
                {
                auto const end  = message . find('\n');
                auto       line = message . substr(0U, end);
                if (line . ends_with('\r'))
                    {
                    line . remove_suffix(1U);
                    }
                active . stream << prefix << line << '\n';
                if (end == std::string_view::npos || end + 1U == message . size())
                    {
                    break;
                    }
                message . remove_prefix(end + 1U);
                }
            if (!active . stream . flush())
                {
                file_minimum . store(LogLevel::Off, std::memory_order_relaxed);
                }
            }
        catch (...)
            {
            // Logging remains best-effort if a formatter or sink fails.
            }
        }

    void log_path(
            LogLevel const                level,
            std::string_view const        subsystem,
            std::string_view              message,
            std::filesystem::path const & path,
            std::string_view              detail
            ) noexcept
        {
        if (!log_enabled(level))
            {
            return;
            }
        try
            {
            auto const             bytes = path . u8string();
            std::string_view const utf8(reinterpret_cast <char const *>(bytes . data()), bytes . size());
            log(level, subsystem, std::format("{}: {}{}{}", message, utf8, detail . empty() ? "" : " | ", detail));
            }
        catch (...)
            {
            log(level, subsystem, message);
            }
        }
    } // namespace tajs::core
