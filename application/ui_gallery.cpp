#include "application/commands.h"

#include "editor/ui_gallery_window.h"

#include <windows.h>

#include <iostream>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace tajs::application {
void launch_ui_gallery(bool warp, bool validation) {
    auto const executable = executable_path();
    auto       arguments = L"\"" + executable.wstring() + L"\" --ui-gallery";
    if (warp) {
        arguments += L" --warp";
    }
    if (validation) {
        arguments += L" --validate";
    }
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(executable.c_str(), arguments.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &startup,
                        &process)) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Could not open TajsUI Gallery");
    }
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
}

int run_ui_gallery_command(int argc, wchar_t** argv) {
    std::filesystem::path script;
    bool                  warp = false;
    bool                  validation = false;
    bool                  starting = false;
    try {
        for (int i = 1; i < argc; ++i) {
            std::wstring_view const arg = argv[i];
            if (arg == L"--warp") {
                warp = true;
            } else if (arg == L"--validate") {
                validation = true;
            } else if (arg == L"--ui-script" && i + 1 < argc) {
                script = argv[++i];
            } else if (arg == L"--help") {
                std::cout << "TajsEngine --ui-gallery [--ui-script FILE] [--warp] [--validate]\n";
                return 0;
            } else {
                throw std::invalid_argument("Run TajsEngine --ui-gallery --help for the supported options.");
            }
        }
        starting = true;
        editor::run_ui_gallery(runtime_assets(), warp, validation, script);
        return 0;
    } catch (std::exception const& error) {
        std::cerr << "TajsUI Gallery: " << error.what() << '\n';
        if (starting && script.empty()) {
            MessageBoxA(nullptr, error.what(), "TajsUI Gallery", MB_OK | MB_ICONERROR);
        }
        return 1;
    }
}
} // namespace tajs::application
