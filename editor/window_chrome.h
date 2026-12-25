#pragma once

#include "engine/platform/window.h"
#include "engine/ui/tajs_ui.h"

namespace tajs::editor {
// Nominal caption height at the reference style. Actual captions follow UiStyle::caption_height.
inline constexpr float window_caption_height = 44.F;

[[nodiscard]] float window_caption_buttons_width(platform::Window const& window);
// The caption widget's placement height is the host chrome metric. Native caption hit testing reads its bounds.
ui::Widget& add_window_caption(ui::Widget& root, platform::Window& window, float width, std::wstring name, ui::UiStyle const& style,
                               float title_limit = std::numeric_limits<float>::infinity());
[[nodiscard]] platform::CaptionHit window_caption_hit(ui::Tree& tree, ui::Point point);
} // namespace tajs::editor
