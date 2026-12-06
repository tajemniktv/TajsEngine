#include "editor/asset_document_window.h"

#include "engine/graphics/d3d12/device.h"

namespace tajs::editor {

AssetDocumentWindow::AssetDocumentWindow(HWND owner, graphics::Device& device, assets::AssetId asset_id)
    : asset(asset_id), window(nullptr, owner), workspace(window), automation(window.handle()),
      surface(device.create_presentation_surface(window.handle())) {
    constexpr auto modifier = static_cast<BYTE>(FVIRTKEY | FCONTROL);
    std::array     shortcuts{ACCEL{modifier, 'S', static_cast<WORD>(Action::SaveProject)},
                             ACCEL{modifier, 'Z', static_cast<WORD>(Action::Undo)}, ACCEL{modifier, 'Y', static_cast<WORD>(Action::Redo)}};
    window.set_shortcuts(shortcuts);
    window.set_handler([this](UINT message, WPARAM wparam, LPARAM lparam) -> std::optional<LRESULT> {
        if (message == WM_GETOBJECT) {
            return automation.object(wparam, lparam, workspace.semantic_tree());
        }
        if (message == platform::UiAutomation::action_message) {
            automation.perform_pending(workspace.semantic_tree());
            return 0;
        }
        if (message == WM_CLOSE) {
            workspace.cancel_input();
            closing = true;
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
                shortcut_events.push_back({.action = action});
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
        {}, [this] { return workspace.text_caret(); });
    workspace.show_asset_tool(asset);
}

} // namespace tajs::editor
