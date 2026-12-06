#include "engine/platform/atomic_file.h"
#include "engine/core/log.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>

namespace tajs::platform
    {
    void write_atomic_file(std::filesystem::path const & path, std::function <void(std::ostream &)> const & write)
        {
        static std::atomic <std::uint64_t> sequence{0U};
        std::filesystem::path              temporary;
        std::ofstream                      target;
        for (unsigned attempt = 0U; attempt < 16U; ++attempt)
            {
            temporary = path;
            temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
                    std::to_wstring(sequence . fetch_add(1U, std::memory_order_relaxed)) + L".tmp";
            target . open(temporary, std::ios::binary | std::ios::noreplace);
            if (target)
                {
                break;
                }
            if (std::error_code error; !exists(temporary, error))
                {
                break;
                }
            }
        if (!target)
            {
            throw std::runtime_error("Could not create a temporary file in the selected directory.");
            }

        try
            {
            write(target);
            target . close();
            if (!target)
                {
                throw std::runtime_error("Could not finish writing the selected file.");
                }
            for (unsigned attempt = 1U; ; ++attempt)
                {
                constexpr DWORD flags{MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH};
                if (MoveFileExW(temporary . c_str(), path . c_str(), flags) != FALSE)
                    {
                    return;
                    }
                // Another process can briefly hold the destination open during a concurrent replacement.
                constexpr unsigned max_publish_attempts = 5U;
                constexpr DWORD denied{ERROR_ACCESS_DENIED};
                constexpr DWORD shared{ERROR_SHARING_VIOLATION};
                if (DWORD const reason = GetLastError();
                    attempt == max_publish_attempts || (reason != denied && reason != shared))
                    {
                    std::error_code const error(static_cast <int>(reason), std::system_category());
                    throw std::filesystem::filesystem_error("Could not replace the selected file", path, error);
                    }
                Sleep(5U);
                }
            }
        catch (...)
            {
            if (target . is_open())
                {
                target . exceptions(std::ios::goodbit);
                target . close();
                }
            if (std::error_code cleanup_error; !remove(temporary, cleanup_error) && cleanup_error)
                {
                log_format(core::LogLevel::Debug, "files", "Could not clean up an atomic write (error {})", cleanup_error . value());
                }
            throw;
            }
        }
    } // namespace tajs::platform
