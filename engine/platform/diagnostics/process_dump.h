#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

namespace tajs::platform::diagnostics {
struct ProcessDumpRequest {
    std::uint32_t         process_id = 0;
    std::filesystem::path directory;
    bool                  full_memory = false;
    std::uint32_t         timeout_ms = 30000;
    std::uint64_t         maximum_bytes = 256ULL * 1024 * 1024;
};
struct ProcessDumpResult {
    bool                  complete = false;
    bool                  canceled = false;
    std::uint32_t         error = 0;
    std::uint32_t         flags = 0;
    std::uint64_t         bytes = 0;
    std::uint64_t         begin_qpc = 0, end_qpc = 0, qpc_frequency = 0;
    std::uint64_t         process_creation_filetime = 0;
    std::filesystem::path image_path, dump_path;
    std::string           reason;
};
// Explicit external-process operation. The target may pause during collection.
// Creates a new directory, never elevates, and never waits for GPU completion.
// Timeout is cooperative; byte capacity is enforced on every DbgHelp write.
ProcessDumpResult write_process_dump(ProcessDumpRequest const& request);
} // namespace tajs::platform::diagnostics
