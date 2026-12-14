#include "engine/core/tasks.h"
#include "application/commands.h"

#include <iostream>
#include <algorithm>
#include <string_view>

int wmain(int argc, wchar_t** argv) {
    tajs::core::HostTasks tasks;

    using namespace tajs::application;
    if (argc > 1) {
        auto const command = std::wstring_view(argv[1]);
        // CTest's discovery module passes GoogleTest arguments before EXTRA_ARGS.
        bool const test_mode = command == L"--test" ||
                               (command.starts_with(L"--gtest_") &&
                                std::any_of(argv + 2, argv + argc, [](wchar_t const* arg) { return std::wstring_view(arg) == L"--test"; }));
        if (test_mode) {
#if defined(TAJS_WITH_NATIVE_TESTS)
            return run_native_tests(argc, argv);
#else
            std::cerr << "Native tests are unavailable in this build.\n";
            return 2;
#endif
        }
        if (command == L"--storage")
            return run_storage(argc - 1, argv + 1);
        if (command == L"--diagnostics")
            return run_session_tool(argc - 1, argv + 1);
        if (command == L"--diagnostics-probe")
            return run_diagnostics_probe(argc - 1, argv + 1);
        if (command == L"--gltf-runtime-probe")
            return run_gltf_runtime_probe(argc - 1, argv + 1);
        if (command == L"--gltf-render-probe")
            return run_gltf_render_probe(argc - 1, argv + 1);
        if (command == L"--benchmark-ecs")
            return run_ecs_benchmark(argc - 1, argv + 1);
        if (command == L"--ui-gallery")
            return run_ui_gallery_command(argc - 1, argv + 1);
    }
    return run_application(argc, argv);
}
