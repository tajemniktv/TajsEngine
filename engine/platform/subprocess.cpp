#include "engine/platform/subprocess.h"
#include "engine/core/diagnostics/diagnostics.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace tajs::platform {
namespace {
class Handle {
public:
    explicit Handle(HANDLE value = nullptr) : value_(value) {}
    ~Handle() {
        if (value_ && value_ != INVALID_HANDLE_VALUE)
            CloseHandle(value_);
    }
    Handle(Handle const&) = delete;
    Handle& operator=(Handle const&) = delete;
    HANDLE get() const { return value_; }

private:
    HANDLE value_;
};
[[noreturn]] void failed(char const* message) {
    throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), message);
}
std::wstring quote(std::wstring const& argument) {
    if (argument.find(L'\0') != std::wstring::npos)
        throw std::invalid_argument("A subprocess argument contains a NUL character.");
    std::wstring result(1, L'"');
    std::size_t  slashes = 0;
    for (auto c : argument) {
        if (c == L'\\') {
            ++slashes;
            continue;
        }
        if (c == L'"') {
            result.append(slashes * 2 + 1, L'\\');
            result += c;
        } else {
            result.append(slashes, L'\\');
            result += c;
        }
        slashes = 0;
    }
    result.append(slashes * 2, L'\\');
    result += L'"';
    return result;
}
} // namespace

unsigned current_process_id() noexcept { return GetCurrentProcessId(); }

void launch_instance(std::span<std::wstring const> arguments) {
    std::wstring executable(32768, L'\0');
    auto const   length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size())
        failed("Locate executable for restart");
    executable.resize(length);
    auto command = quote(executable);
    for (auto const& argument : arguments)
        command += L" " + quote(argument);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
        failed("Restart application");
    Handle const thread(process.hThread), application(process.hProcess);
}

ProcessResult run_process(std::filesystem::path const& executable, std::span<std::wstring const> arguments,
                          std::filesystem::path const& working_directory, std::chrono::milliseconds timeout,
                          std::chrono::milliseconds idle_timeout) {
    TAJS_PROFILE_SCOPE_CATEGORY("Process.Run", tajs::diagnostics::Category::Asset);
    if (!executable.is_absolute() || !std::filesystem::is_regular_file(executable) || timeout.count() <= 0) {
        throw std::invalid_argument("A subprocess needs an existing absolute executable and a positive timeout.");
    }
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE              pipe_read = nullptr, pipe_write = nullptr;
    if (!CreatePipe(&pipe_read, &pipe_write, &security, 0))
        failed("Could not create subprocess output pipe");
    Handle read(pipe_read), write(pipe_write);
    if (!SetHandleInformation(read.get(), HANDLE_FLAG_INHERIT, 0))
        failed("Could not configure subprocess output pipe");
    Handle null_input(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &security, OPEN_EXISTING, 0, nullptr));
    if (null_input.get() == INVALID_HANDLE_VALUE)
        failed("Could not open subprocess input");
    Handle job(CreateJobObjectW(nullptr, nullptr));
    if (!job.get())
        failed("Could not create subprocess job");
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)))
        failed("Could not configure subprocess job");
    std::wstring command = quote(executable.native());
    for (auto const& argument : arguments) {
        command += L' ';
        command += quote(argument);
    }
    if (command.size() >= 32767)
        throw std::invalid_argument("Subprocess command line exceeds the Windows limit.");
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = null_input.get();
    startup.hStdOutput = startup.hStdError = write.get();
    PROCESS_INFORMATION info{};
    if (!CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr,
                        working_directory.empty() ? nullptr : working_directory.c_str(), &startup, &info))
        failed("Could not start subprocess");
    Handle process(info.hProcess), thread(info.hThread);
    if (!AssignProcessToJobObject(job.get(), process.get())) {
        auto const error = GetLastError();
        TerminateProcess(process.get(), 1);
        SetLastError(error);
        failed("Could not contain subprocess in its job");
    }
    if (ResumeThread(thread.get()) == static_cast<DWORD>(-1))
        failed("Could not resume subprocess");
    ProcessResult         result;
    auto const            start = std::chrono::steady_clock::now();
    auto                  last_output = start;
    constexpr std::size_t maximum_log = 8ULL * 1024 * 1024;
    auto const            drain = [&] {
        std::array<char, 16384> buffer{};
        for (unsigned iteration = 0; iteration < 64; ++iteration) {
            DWORD available = 0;
            if (!PeekNamedPipe(read.get(), nullptr, 0, nullptr, &available, nullptr)) {
                if (GetLastError() == ERROR_BROKEN_PIPE)
                    return;
                failed("Could not inspect subprocess output");
            }
            if (available == 0)
                return;
            DWORD count = 0;
            if (!ReadFile(read.get(), buffer.data(), std::min(available, static_cast<DWORD>(buffer.size())), &count, nullptr)) {
                if (GetLastError() == ERROR_BROKEN_PIPE)
                    return;
                failed("Could not read subprocess output");
            }
            last_output = std::chrono::steady_clock::now();
            result.output.append(buffer.data(), count);
            if (result.output.size() > maximum_log) {
                result.output.erase(0, result.output.size() - maximum_log);
                result.output_truncated = true;
            }
        }
    };
    for (;;) {
        drain();
        auto const status = [&] {
            TAJS_PROFILE_WAIT("Process.Wait");
            return WaitForSingleObject(process.get(), 20);
        }();
        if (status == WAIT_OBJECT_0)
            break;
        if (status == WAIT_FAILED)
            failed("Could not wait for subprocess");
        auto const now = std::chrono::steady_clock::now();
        if (now - start >= timeout || (idle_timeout.count() > 0 && now - last_output >= idle_timeout)) {
            result.timed_out = true;
            if (!TerminateJobObject(job.get(), 124))
                failed("Could not stop timed out subprocess");
            static_cast<void>(WaitForSingleObject(process.get(), 10000));
            break;
        }
    }
    drain();
    DWORD code = 0;
    if (!GetExitCodeProcess(process.get(), &code))
        failed("Could not read subprocess exit code");
    result.exit_code = code;
    if (WaitForSingleObject(process.get(), 0) == WAIT_OBJECT_0) {
        result.completed_process_id = info.dwProcessId;
    }
    return result;
}
} // namespace tajs::platform
