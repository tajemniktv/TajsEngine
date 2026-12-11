#pragma once

#include "engine/platform/window.h"
#include "engine/ui/tajs_ui.h"

namespace tajs::editor {
inline constexpr float window_caption_height = 44.F;

[[nodiscard]] float window_caption_buttons_width(platform::Window const& window);
ui::Widget& add_window_caption(ui::Widget& root, platform::Window& window, float width, std::wstring name,
                               float title_limit = std::numeric_limits<float>::infinity());
[[nodiscard]] platform::CaptionHit window_caption_hit(ui::Tree& tree, ui::Point point);
} // namespace tajs::editor
