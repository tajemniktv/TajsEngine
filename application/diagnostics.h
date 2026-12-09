#pragma once

#include <filesystem>
#include <optional>

namespace tajs::application {
struct Options;

class DiagnosticsSession {
public:
    DiagnosticsSession() = default;
    DiagnosticsSession(DiagnosticsSession const&) = delete;
    DiagnosticsSession& operator=(DiagnosticsSession const&) = delete;
    ~DiagnosticsSession();

    void begin(Options const& options, std::filesystem::path const& shaders);
    void finish();

private:
    bool started_ = false;
};

std::optional<int> run_diagnostics_command(Options const& options, int argc);
int write_graphics_info(Options const& options, int argc, wchar_t** argv);
} // namespace tajs::application
