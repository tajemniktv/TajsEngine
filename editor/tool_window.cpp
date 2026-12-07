#include "editor/tool_window.h"

#include "engine/graphics/d3d12/device.h"

namespace tajs::editor {

ToolWindow::ToolWindow(HWND owner, graphics::Device& device, ToolRole tool_role)
    : role(tool_role), window(nullptr, owner), workspace(window), automation(window.handle()),
      surface(device.create_presentation_surface(window.handle())) {
    constexpr auto modifier = static_cast<BYTE>(FVIRTKEY | FCONTROL);
    std::array     shortcuts{ACCEL{modifier, 'S', static_cast<WORD>(Action::Save)}, ACCEL{modifier, 'Z', static_cast<WORD>(Action::Undo)},
                             ACCEL{modifier, 'Y', static_cast<WORD>(Action::Redo)}};
    window.set_shortcuts(shortcuts);
    window.set_handler([this](UINT message, WPARAM wparam, LPARAM lparam) -> std::optional<LRESULT> {
        if (message == WM_GETOBJECT) {
            return automation.object(wparam, lparam, workspace.semantic_tree());
        }
        if (message == ui::UiAutomation::action_message) {
            automation.perform_pending(workspace.semantic_tree());
            return 0;
        }
        if (message == WM_CLOSE) {
            if (role == ToolRole::Document) {
                workspace.close_active_document();
            } else {
                workspace.command({.action = Action::ClosePreferences});
            }
            return 0;
        }
        if (message == WM_COMMAND && HIWORD(wparam) == 1) {
            auto const  action = static_cast<Action>(LOWORD(wparam));
            auto const* focused = workspace.semantic_tree().focused();
            if (focused && focused->role == ui::Role::TextField && (action == Action::Undo || action == Action::Redo)) {
                workspace.input({.type = ui::InputType::KeyDown,
                                 .key = static_cast<std::uint32_t>(action == Action::Undo ? L'Z' : L'Y'),
                                 .control = true});
            } else {
                workspace.command({.action = action});
            }
            return 0;
        }
        return std::nullopt;
    });
    window.set_ui_input(
        [this](ui::InputEvent const& event) {
            auto const handled = workspace.input(event);
            window.set_ui_capture(workspace.input_captured());
            return handled;
        },
        [this](POINT point) {
            auto const scale = window.dpi_scale();
            return workspace.viewport_interactive({static_cast<float>(point.x) / scale, static_cast<float>(point.y) / scale});
        },
        [this] { return workspace.text_caret(); });
}

} // namespace tajs::editor
