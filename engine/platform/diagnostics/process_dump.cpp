#include "engine/platform/diagnostics/process_dump.h"

#include <Windows.h>
#include <DbgHelp.h>
#include <algorithm>
#include <mutex>
#include <stdexcept>
#include <system_error>

namespace tajs::platform::diagnostics {
namespace {
class Handle {
public:
    explicit Handle(HANDLE value) : value_(value) {}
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
[[noreturn]] void fail(char const* action) { throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), action); }
struct WriteState {
    HANDLE        file;
    ULONGLONG     deadline;
    std::uint64_t maximum;
    std::uint64_t bytes = 0;
    DWORD         error = ERROR_SUCCESS;
};
BOOL CALLBACK dump_callback(void* parameter, MINIDUMP_CALLBACK_INPUT* input, MINIDUMP_CALLBACK_OUTPUT* output) noexcept {
    auto& state = *static_cast<WriteState*>(parameter);
    switch (input->CallbackType) {
        case CancelCallback:
            output->CheckCancel = TRUE;
            output->Cancel = GetTickCount64() >= state.deadline || state.error != ERROR_SUCCESS;
            if (output->Cancel && state.error == ERROR_SUCCESS)
                state.error = ERROR_TIMEOUT;
            return TRUE;
        case IoStartCallback:
            output->Status = S_FALSE; // Own I/O so the byte limit is a hard boundary.
            return TRUE;
        case IoWriteAllCallback: {
            auto const& io = input->Io;
            if (GetTickCount64() >= state.deadline)
                state.error = ERROR_TIMEOUT;
            if (io.Offset > state.maximum || io.BufferBytes > state.maximum - io.Offset)
                state.error = ERROR_FILE_TOO_LARGE;
            if (state.error != ERROR_SUCCESS) {
                output->Status = HRESULT_FROM_WIN32(state.error);
                return FALSE;
            }
            LARGE_INTEGER offset{};
            offset.QuadPart = static_cast<LONGLONG>(io.Offset);
            DWORD written = 0;
            if (!SetFilePointerEx(state.file, offset, nullptr, FILE_BEGIN) ||
                !WriteFile(state.file, io.Buffer, io.BufferBytes, &written, nullptr) || written != io.BufferBytes) {
                state.error = GetLastError();
                if (state.error == ERROR_SUCCESS)
                    state.error = ERROR_WRITE_FAULT;
                output->Status = HRESULT_FROM_WIN32(state.error);
                return FALSE;
            }
            state.bytes = (std::max)(state.bytes, io.Offset + io.BufferBytes);
            output->Status = S_OK;
            return TRUE;
        }
        case IoFinishCallback:
            output->Status = S_OK;
            return TRUE;
        case IsProcessSnapshotCallback:
            output->Status = S_OK; // A live process handle, not a PSS snapshot.
            return TRUE;
        case IncludeVmRegionCallback:
            output->Continue = TRUE;
            return TRUE;
        case MemoryCallback:
        case RemoveMemoryCallback:
        case ReadMemoryFailureCallback:
        case WriteKernelMinidumpCallback:
            return FALSE;
        default:
            return TRUE;
    }
}
} // namespace

ProcessDumpResult write_process_dump(ProcessDumpRequest const& request) {
    if (!request.process_id || request.process_id == GetCurrentProcessId() || request.directory.empty()) {
        throw std::invalid_argument("A different live process ID and a new output directory are required");
    }
    if (request.timeout_ms < 100 || request.timeout_ms > 600000 || request.maximum_bytes < 1024 * 1024 ||
        request.maximum_bytes > 64ULL * 1024 * 1024 * 1024) {
        throw std::invalid_argument("Dump limits must be 100..600000 ms and 1 MiB..64 GiB");
    }
    Handle process(OpenProcess(PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | SYNCHRONIZE, FALSE, request.process_id));
    if (!process.get())
        fail("Open dump target");
    if (WaitForSingleObject(process.get(), 0) != WAIT_TIMEOUT)
        throw std::invalid_argument("Dump target has exited");
    ProcessDumpResult result;
    std::wstring      image(32768, L'\0');
    DWORD             image_size = static_cast<DWORD>(image.size());
    if (!QueryFullProcessImageNameW(process.get(), 0, image.data(), &image_size))
        fail("Read target image");
    image.resize(image_size);
    result.image_path = image;
    FILETIME creation{}, exit{}, kernel{}, user{};
    if (!GetProcessTimes(process.get(), &creation, &exit, &kernel, &user))
        fail("Read process identity");
    result.process_creation_filetime = (static_cast<std::uint64_t>(creation.dwHighDateTime) << 32U) | creation.dwLowDateTime;
    if (!std::filesystem::create_directory(request.directory))
        throw std::invalid_argument("Dump directory already exists");
    result.dump_path = request.directory / L"process.partial.dmp";
    result.flags = MiniDumpNormal | MiniDumpWithThreadInfo | MiniDumpWithFullMemoryInfo | MiniDumpWithUnloadedModules;
    if (request.full_memory)
        result.flags |= MiniDumpWithFullMemory;
    LARGE_INTEGER tick{}, frequency{};
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&tick);
    result.qpc_frequency = static_cast<std::uint64_t>(frequency.QuadPart);
    result.begin_qpc = static_cast<std::uint64_t>(tick.QuadPart);
    {
        Handle file(
            CreateFileW(result.dump_path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (file.get() == INVALID_HANDLE_VALUE)
            fail("Create dump output");
        WriteState                    state{file.get(), GetTickCount64() + request.timeout_ms, request.maximum_bytes};
        MINIDUMP_CALLBACK_INFORMATION callback{dump_callback, &state};
        // This helper has one request per process. Protect other callers as well:
        // DbgHelp functions are not thread safe.
        static std::mutex dbghelp_mutex;
        std::lock_guard   lock(dbghelp_mutex);
        bool const written = MiniDumpWriteDump(process.get(), request.process_id, file.get(), static_cast<MINIDUMP_TYPE>(result.flags),
                                               nullptr, nullptr, &callback) != FALSE;
        auto const write_error = written ? ERROR_SUCCESS : GetLastError();
        result.complete = written && state.error == ERROR_SUCCESS;
        result.error = result.complete ? ERROR_SUCCESS : state.error != ERROR_SUCCESS ? state.error : write_error;
        if (result.complete && !FlushFileBuffers(file.get())) {
            result.complete = false;
            result.error = GetLastError();
        }
        LARGE_INTEGER size{};
        if (GetFileSizeEx(file.get(), &size) && size.QuadPart >= 0) {
            // A failed WriteFile may still have written a partial block.
            result.bytes = static_cast<std::uint64_t>(size.QuadPart);
        } else {
            result.bytes = state.bytes;
            if (result.complete) {
                result.complete = false;
                result.error = GetLastError();
            }
        }
        result.canceled = result.error == ERROR_TIMEOUT || result.error == ERROR_FILE_TOO_LARGE || result.error == ERROR_CANCELLED ||
                          result.error == static_cast<DWORD>(HRESULT_FROM_WIN32(ERROR_CANCELLED));
    }
    QueryPerformanceCounter(&tick);
    result.end_qpc = static_cast<std::uint64_t>(tick.QuadPart);
    if (result.complete) {
        auto final_path = request.directory / L"process.dmp";
        std::filesystem::rename(result.dump_path, final_path);
        result.dump_path = std::move(final_path);
        result.reason = "Manual external-process dump; no exception context supplied";
    } else {
        result.reason = "Incomplete dump; retained with .partial.dmp extension";
    }
    return result;
}
} // namespace tajs::platform::diagnostics
