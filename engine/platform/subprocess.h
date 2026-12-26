#pragma once

#include <chrono>
#include <filesystem>
#include <span>
#include <string>

namespace tajs::platform {
[[nodiscard]] unsigned current_process_id() noexcept;

// Start an independent instance of the current executable. The caller owns
// the decision to exit only after Windows accepts the launch.
void launch_instance(std::span<std::wstring const> arguments);

struct ProcessResult {
    unsigned    exit_code = 0;
    unsigned    completed_process_id = 0;
    bool        timed_out = false;
    bool        output_truncated = false;
    std::string output;
};

// Runs one executable directly (no shell), captures a bounded diagnostic log,
// and terminates its process tree on timeout or exceptional unwinding.
ProcessResult run_process(std::filesystem::path const& executable, std::span<std::wstring const> arguments,
                          std::filesystem::path const& working_directory, std::chrono::milliseconds timeout,
                          std::chrono::milliseconds idle_timeout = {});
} // namespace tajs::platform
