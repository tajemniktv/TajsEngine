#include "application/project_launcher.h"

#include "editor/recent_projects.h"
#include "editor/scene_tools.h"
#include "engine/core/log.h"
#include "engine/platform/window.h"
#include "engine/project/native_project.h"

#include <stdexcept>
#include <system_error>

namespace tajs::application {
namespace {
enum : WORD { recent_projects = 1001, project_path, browse_project, create_project, forget_project, startup_status };

constexpr std::array project_controls{
    platform::DialogControl{platform::DialogControlClass::Static, 0xFFFF, SS_LEFT, 12, 12, 318, 12, L"&Recent projects"},
    platform::DialogControl{platform::DialogControlClass::ListBox, recent_projects,
                            LBS_NOTIFY | LBS_NOINTEGRALHEIGHT | WS_VSCROLL | WS_TABSTOP | WS_BORDER, 12, 26, 318, 103, L""},
    platform::DialogControl{platform::DialogControlClass::Edit, project_path, ES_AUTOHSCROLL | ES_READONLY | WS_TABSTOP | WS_BORDER, 12,
                            134, 318, 15, L""},
    platform::DialogControl{platform::DialogControlClass::Button, forget_project, BS_PUSHBUTTON | WS_TABSTOP, 12, 163, 57, 16, L"&Remove"},
    platform::DialogControl{platform::DialogControlClass::Button, browse_project, BS_PUSHBUTTON | WS_TABSTOP, 78, 163, 57, 16, L"&Browse…"},
    platform::DialogControl{platform::DialogControlClass::Button, create_project, BS_PUSHBUTTON | WS_TABSTOP, 141, 163, 57, 16,
                            L"&Create…"},
    platform::DialogControl{platform::DialogControlClass::Button, IDOK, BS_DEFPUSHBUTTON | WS_TABSTOP, 210, 163, 57, 16, L"&Open"},
    platform::DialogControl{platform::DialogControlClass::Button, IDCANCEL, BS_PUSHBUTTON | WS_TABSTOP, 273, 163, 57, 16, L"Cancel"},
};
constexpr std::array startup_controls{
    platform::DialogControl{platform::DialogControlClass::Static, startup_status, SS_LEFT, 13, 20, 210, 16, L""},
};

struct Launcher {
    std::vector<editor::RecentProject> recent;
    std::filesystem::path              selected;

    editor::RecentProject const* selection(HWND dialog) const {
        auto const index = SendDlgItemMessageW(dialog, recent_projects, LB_GETCURSEL, 0, 0);
        return index >= 0 && static_cast<std::size_t>(index) < recent.size() ? &recent[static_cast<std::size_t>(index)] : nullptr;
    }

    void update_selection(HWND dialog) const {
        auto const* entry = selection(dialog);
        SetDlgItemTextW(dialog, project_path, entry ? entry->path.c_str() : L"");
        EnableWindow(GetDlgItem(dialog, IDOK), entry != nullptr);
        EnableWindow(GetDlgItem(dialog, forget_project), entry != nullptr);
    }

    void reload(HWND dialog) {
        recent = editor::recent_projects();
        SendDlgItemMessageW(dialog, recent_projects, LB_RESETCONTENT, 0, 0);
        for (auto const& entry : recent) {
            auto const label = entry.name.empty() ? entry.path.stem().wstring() : entry.name;
            SendDlgItemMessageW(dialog, recent_projects, LB_ADDSTRING, 0, reinterpret_cast<LPARAM>(label.c_str()));
        }
        if (!recent.empty())
            SendDlgItemMessageW(dialog, recent_projects, LB_SETCURSEL, 0, 0);
        update_selection(dialog);
    }

    void open(HWND dialog, std::filesystem::path const& path) {
        if (path.empty())
            return;
        scene::NativeProject const project(path);
        selected = project.path();
        EndDialog(dialog, IDOK);
    }

    void create(HWND dialog) {
        auto const path = platform::select_project_descriptor(dialog, true, L"Project.tproject");
        if (path.empty())
            return;
        if (std::filesystem::exists(path)) {
            throw std::invalid_argument("A project already uses this file name. Choose a new project file.");
        }
        scene::create_native_scene_project(path, editor::utf8(path.stem().native()));
        open(dialog, path);
    }
};

INT_PTR CALLBACK launcher_proc(HWND dialog, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_INITDIALOG) {
        auto* launcher = reinterpret_cast<Launcher*>(lparam);
        SetWindowLongPtrW(dialog, DWLP_USER, reinterpret_cast<LONG_PTR>(launcher));
        try {
            launcher->reload(dialog);
        } catch (std::exception const& error) {
            core::log_format(core::LogLevel::Warning, "launcher", "Could not load recent projects: {}", error.what());
            launcher->update_selection(dialog);
        }
        if (launcher->recent.empty()) {
            SetFocus(GetDlgItem(dialog, browse_project));
            return FALSE;
        }
        return TRUE;
    }
    if (message == WM_CLOSE || (message == WM_COMMAND && LOWORD(wparam) == IDCANCEL)) {
        EndDialog(dialog, IDCANCEL);
        return TRUE;
    }
    if (message != WM_COMMAND)
        return FALSE;
    auto& launcher = *reinterpret_cast<Launcher*>(GetWindowLongPtrW(dialog, DWLP_USER));
    try {
        switch (LOWORD(wparam)) {
            case recent_projects:
                launcher.update_selection(dialog);
                if (HIWORD(wparam) == LBN_DBLCLK) {
                    if (auto const* entry = launcher.selection(dialog))
                        launcher.open(dialog, entry->path);
                }
                return TRUE;
            case IDOK:
                if (auto const* entry = launcher.selection(dialog))
                    launcher.open(dialog, entry->path);
                return TRUE;
            case browse_project:
                launcher.open(dialog, platform::select_project_descriptor(dialog, false));
                return TRUE;
            case create_project:
                launcher.create(dialog);
                return TRUE;
            case forget_project:
                if (auto const* entry = launcher.selection(dialog)) {
                    editor::forget_project(entry->path);
                    launcher.reload(dialog);
                }
                return TRUE;
            default:
                return FALSE;
        }
    } catch (std::exception const& error) {
        auto const message_text = editor::wide(error.what());
        MessageBoxW(dialog, message_text.c_str(), L"TajsEngine Projects", MB_OK | MB_ICONERROR);
        return TRUE;
    }
}

INT_PTR CALLBACK startup_proc(HWND, UINT, WPARAM, LPARAM) { return FALSE; }
} // namespace

std::filesystem::path select_project() {
    Launcher   launcher;
    auto const layout = platform::dialog_template(L"TajsEngine Projects", WS_SYSMENU, 342, 190, project_controls);
    auto const result = DialogBoxIndirectParamW(GetModuleHandleW(nullptr), reinterpret_cast<DLGTEMPLATE const*>(layout.data()), nullptr,
                                                launcher_proc, reinterpret_cast<LPARAM>(&launcher));
    if (result == -1)
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "Could not show the project launcher");
    return std::move(launcher.selected);
}

EditorStartupWindow::EditorStartupWindow() {
    auto const layout = platform::dialog_template(L"Starting TajsEngine", 0, 236, 56, startup_controls);
    window_ = CreateDialogIndirectParamW(GetModuleHandleW(nullptr), reinterpret_cast<DLGTEMPLATE const*>(layout.data()), nullptr,
                                         startup_proc, 0);
}

EditorStartupWindow::~EditorStartupWindow() { close(); }

void EditorStartupWindow::show_stage(wchar_t const* stage) {
    if (window_) {
        SetDlgItemTextW(window_, startup_status, stage);
        ShowWindow(window_, SW_SHOWNORMAL);
        RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
    }
}

void EditorStartupWindow::close() {
    if (window_) {
        DestroyWindow(window_);
        window_ = nullptr;
    }
}
} // namespace tajs::application
