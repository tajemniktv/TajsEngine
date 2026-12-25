#include "editor/window_chrome.h"

#include "editor/ui_theme.h"
#include "engine/core/log.h"
#include "engine/ui/controls/controls.h"

#include <algorithm>

namespace tajs::editor {
namespace {
constexpr float button_width = 42.F;
constexpr auto  caption_id = "workspace.title";
constexpr auto  maximize_id = "title.maximize";

struct CaptionButtons {
    bool close;
    bool maximize;
    bool minimize;
};

CaptionButtons caption_buttons(platform::Window const& window) {
    auto const style = GetWindowLongPtrW(window.handle(), GWL_STYLE);
    bool const system_menu = (style & WS_SYSMENU) != 0;
    return {.close = system_menu,
            .maximize = system_menu && (style & WS_MAXIMIZEBOX) != 0,
            .minimize = system_menu && (style & WS_MINIMIZEBOX) != 0 && !GetWindow(window.handle(), GW_OWNER)};
}

void add_button(ui::Widget& caption, std::string id, float x, float height, std::wstring label, wchar_t glyph, std::function<void()> invoke,
                bool close = false) {
    auto button = ui::control_widget(std::move(id), ui::Role::Button, {x, 0.F, button_width, height}, std::move(label));
    ui::bind_button(button, std::move(invoke));
    button.on_paint = [glyph, close](ui::Widget const& self, ui::DrawList& out) {
        if (self.hovered || self.focused) {
            auto const fill = close && self.hovered ? ui::rgb(0x9b3447U) : self.captured ? editor_theme.field : editor_theme.selection;
            out.rectangle(self.bounds, fill, 0.F, self.focused ? editor_theme.focus : ui::Color{.a = 0.F});
        }
        out.symbol(self.bounds, glyph, 16.F, editor_theme.text);
    };
    caption.add(std::move(button));
}

void post_caption_command(platform::Window& window, UINT message, WPARAM command = 0) {
    if (!PostMessageW(window.handle(), message, command, 0)) {
        core::log_format(core::LogLevel::Warning, "window", "Could not post caption command (error {})", GetLastError());
    }
}
} // namespace

float window_caption_buttons_width(platform::Window const& window) {
    auto const buttons = caption_buttons(window);
    return button_width * static_cast<float>(buttons.close + buttons.maximize + buttons.minimize);
}

ui::Widget& add_window_caption(ui::Widget& root, platform::Window& window, float width, std::wstring name, ui::UiStyle const& style,
                               float title_limit) {
    float const height = style.caption_height(window_caption_height);
    auto&       caption = root.add(ui::control_widget(caption_id, ui::Role::Group, {0.F, 0.F, width, height}, L"Title bar"));
    caption.block_input = true;
    caption.on_paint = [](ui::Widget const& self, ui::DrawList& out) {
        auto const bounds = self.bounds;
        out.rectangle(bounds, editor_theme.chrome);
        out.rectangle({bounds.x, bounds.bottom() - 1.F, bounds.width, 1.F}, editor_theme.border);
    };
    if (!name.empty()) {
        auto const title_width = std::clamp(width - window_caption_buttons_width(window) - 16.F, 0.F, title_limit);
        auto       brand = ui::control_widget("title.brand", ui::Role::Label, {16.F, 0.F, title_width, height}, std::move(name));
        auto const mark_style = style.override_role(ui::TextRole::Title, {.em_dip = 16.F});
        auto const title_style = style.override_role(ui::TextRole::Title, {.em_dip = 17.F});
        brand.text_style = title_style;
        brand.on_paint = [mark_style, title_style](ui::Widget const& self, ui::DrawList& out) {
            auto const     bounds = self.bounds;
            ui::Rect const icon{bounds.x, bounds.y + (bounds.height - 26.F) * .5F, 26.F, 26.F};
            out.rectangle(icon, editor_theme.selection, 6.F, ui::rgb(0x745491U));
            out.text(icon, L"T", ui::TextRequest{.style = mark_style, .text_align = ui::TextAlign::Center}, editor_theme.text);
            out.text({bounds.x + 36.F, bounds.y, bounds.width - 36.F, bounds.height}, self.label, title_style, editor_theme.text,
                     ui::TextOverflow::Ellipsis);
        };
        caption.add(std::move(brand));
    }

    auto const buttons = caption_buttons(window);
    auto       x = width - window_caption_buttons_width(window);
    if (buttons.minimize) {
        add_button(caption, "title.minimize", x, height, L"Minimize window", L'\uE921',
                   [&window] { post_caption_command(window, WM_SYSCOMMAND, SC_MINIMIZE); });
        x += button_width;
    }
    if (buttons.maximize) {
        bool const maximized = IsZoomed(window.handle()) != FALSE;
        add_button(caption, maximize_id, x, height, maximized ? L"Restore window" : L"Maximize window", maximized ? L'\uE923' : L'\uE922',
                   [&window] { post_caption_command(window, WM_SYSCOMMAND, IsZoomed(window.handle()) ? SC_RESTORE : SC_MAXIMIZE); });
        x += button_width;
    }
    if (buttons.close) {
        add_button(
            caption, "title.close", x, height, L"Close window", L'\uE8BB', [&window] { post_caption_command(window, WM_CLOSE); }, true);
    }
    return caption;
}

platform::CaptionHit window_caption_hit(ui::Tree& tree, ui::Point point) {
    using enum platform::CaptionHit;
    auto const* caption = tree.find(caption_id);
    if (!caption || !caption->visible_bounds.contains(point)) {
        return None;
    }
    auto const* hit = tree.hit_test(point);
    if (hit == caption) {
        return Drag;
    }
    return hit && hit->id == maximize_id ? Maximize : Client;
}
} // namespace tajs::editor
