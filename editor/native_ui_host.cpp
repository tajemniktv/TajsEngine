#include "editor/native_ui_host.h"

#include "editor/ui_theme.h"
#include "editor/window_chrome.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/platform/clipboard.h"

#include <UIAutomation.h>

namespace tajs::editor {
NativeUiHost::NativeUiHost(HWND owner) : window(nullptr, owner), automation(window.handle()) {}

NativeUiHost::NativeUiHost(graphics::Device& device, HWND owner, std::optional<SIZE> initial_size)
    : window(nullptr, owner, initial_size), automation(window.handle()), surface(device.create_presentation_surface(window.handle())) {}

NativeUiHost::~NativeUiHost() {
    window.set_handler({});
    window.set_ui_input({}, {}, {});
}

void NativeUiHost::bind_ui(TreeQuery tree, platform::Window::UiHandler input, platform::Window::CaretQuery caret, HitQuery viewport,
                           platform::Window::Handler handler) {
    tree_ = std::move(tree);
    window.set_handler([this, handler = std::move(handler)](UINT msg, WPARAM wparam, LPARAM lparam) -> std::optional<LRESULT> {
        if (msg == WM_GETOBJECT && static_cast<LONG>(lparam) == UiaRootObjectId) {
            return automation.object(wparam, lparam, tree_());
        }
        if (msg == ui::UiAutomation::action_message) {
            automation.perform_pending(tree_());
            return 0;
        }
        return handler ? handler(msg, wparam, lparam) : std::nullopt;
    });
    window.set_ui_input(
        [this, input = std::move(input)](ui::InputEvent const& event) {
            // Scripted drags span presented frames. Desktop motion in between
            // must neither move the captured control nor claim native capture.
            if (scripted_input && event.type == ui::InputType::PointerMove && tree_().captured())
                return true;
            bool const handled = input(event);
            auto&      current = tree_();
            window.set_ui_capture(current.captured() != nullptr);
            window.set_ui_cursor(current.cursor());
            return handled;
        },
        [this, viewport = std::move(viewport)](POINT point) { return viewport && viewport(dip_point(point)); }, std::move(caret));
}

void NativeUiHost::publish_ui(ui::Tree const& tree) {
    window.refresh_ime_candidate();
    if (automation.requested()) {
        automation.publish(tree);
    }
}

bool NativeUiHost::sync_platform_typography() {
    bool changed = false;
    if (window.take_font_changed()) {
        ui::refresh_font_catalog();
        changed = true;
    }
    if (window.take_text_scale_changed()) {
        ui::notify_system_text_scale(window.system_text_scale(), window.system_text_scale_available());
        changed = true;
    }
    return changed;
}

void NativeUiHost::use_window_chrome() {
    auto const edge = editor_theme.border;
    window.use_client_caption(
        [this](POINT point) {
            auto const dip = dip_point(point);
            if (!tree_ || dip.y < 0.F) {
                return platform::CaptionHit::None;
            }
            return window_caption_hit(tree_(), dip);
        },
        RGB(edge.r * 255.F, edge.g * 255.F, edge.b * 255.F));
}

UiClient NativeUiHost::client() const { return {window.client_size(), window.dpi_scale()}; }

ui::Point NativeUiHost::dip_point(POINT point) const {
    auto const dpi = window.dpi_scale();
    return {static_cast<float>(point.x) / dpi, static_cast<float>(point.y) / dpi};
}

ui::Controls::Clipboard NativeUiHost::clipboard(platform::Window& source) {
    return {.read = [&source] { return platform::read_clipboard_text(source.handle()); },
            .write = [&source](std::wstring_view value) { return platform::write_clipboard_text(source.handle(), value); }};
}
} // namespace tajs::editor
