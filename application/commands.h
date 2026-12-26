#pragma once

#include <filesystem>
#include <optional>

namespace tajs::application {
struct Options;

int run_storage(int argc, wchar_t** argv);
int run_application(int argc, wchar_t** argv);
int run_ui_gallery_command(int argc, wchar_t** argv);
void launch_ui_gallery(bool validation);
#if defined(TAJS_WITH_NATIVE_TESTS)
int run_native_tests(int argc, wchar_t** argv);
#endif
int run_session_tool(int argc, wchar_t** argv);
int run_diagnostics_probe(int argc, wchar_t** argv);
int run_gltf_runtime_probe(int argc, wchar_t** argv);
int run_gltf_render_probe(int argc, wchar_t** argv);
int run_ecs_benchmark(int argc, wchar_t** argv);
std::optional<int> run_project_query(Options const& options, int argc);
bool run_project_command(Options const& options);
void run_experiment_command(Options const& options);
std::filesystem::path executable_path();
std::filesystem::path runtime_assets();
} // namespace tajs::application
