#pragma once

#include "engine/ui/tajs_ui.h"

#include <dwrite.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace tajs::ui {
struct TextLayoutStats {
    std::uint64_t misses = 0;
    std::uint64_t hits = 0;
    std::uint64_t evictions = 0;
    std::uint64_t format_misses = 0;
    std::uint64_t format_hits = 0;
    std::uint64_t format_evictions = 0;
    std::size_t   retained_layouts = 0;
    std::size_t   retained_formats = 0;
    std::size_t   retained_string_bytes = 0;
    double        creation_ms = 0;
};

struct TextMetrics {
    float         width = 0.F;
    float         width_including_trailing_whitespace = 0.F;
    float         height = 0.F;
    float         baseline = 0.F;
    float         ascent = 0.F;
    float         descent = 0.F;
    Rect          ink_bounds{};
    std::uint32_t line_count = 0U;
    bool          trimmed = false;
    std::size_t   visible_length = 0;
};

struct ShapedRunInfo {
    std::wstring           family_name{};
    std::wstring           face_name{};
    std::size_t            text_position = 0;
    std::size_t            text_length = 0;
    std::uint32_t          glyph_count = 0;
    std::uint32_t          missing_glyphs = 0;
    bool                   fallback_family = false;
    bool                   simulated_bold = false;
    bool                   simulated_oblique = false;
    float                  advance_width = 0.F;
    float                  cap_height_dip = 0.F;
    float                  x_height_dip = 0.F;
    float                  ascent_dip = 0.F;
    float                  descent_dip = 0.F;
    std::vector<AxisValue> actual_axes{};
};

[[nodiscard]] IDWriteFactory& text_factory();
[[nodiscard]] Microsoft::WRL::ComPtr<IDWriteTextLayout> text_layout(std::wstring_view text, Size size, TextRequest const& request);
[[nodiscard]] Microsoft::WRL::ComPtr<IDWriteTextLayout> text_layout(std::wstring_view text, Size size, StyleRef const& style,
                                                                    TextOverflow overflow = TextOverflow::Clip);

[[nodiscard]] TextMetrics measure_text_metrics(std::wstring_view text, float width, TextRequest const& request, float max_height = 65536.F);
[[nodiscard]] Size measure_text(std::wstring_view text, float width, StyleRef const& style, TextOverflow overflow = TextOverflow::Wrap);
[[nodiscard]] float role_line_height(StyleRef const& style);
[[nodiscard]] std::vector<ShapedRunInfo> inspect_text_runs(std::wstring_view text, Size box, TextRequest const& request);
[[nodiscard]] TextLayoutStats text_layout_stats();

[[nodiscard]] std::size_t clamp_utf16_boundary(std::wstring_view text, std::size_t offset) noexcept;

[[nodiscard]] std::shared_ptr<TextGeometrySnapshot const>
make_text_geometry_snapshot(std::wstring_view logical_text, std::wstring_view display_text, std::size_t replace_first,
                            std::size_t replace_last, std::size_t preedit_length, Rect interior, Rect visible_clip, float scroll,
                            StyleRef const& style, bool active_edit);

struct TextLine {
    Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
    std::wstring                              source;
    std::size_t                               length;

    TextLine(std::wstring_view text, float height, StyleRef const& style);
    [[nodiscard]] Rect caret(std::size_t position) const;
    [[nodiscard]] std::size_t hit(float x, float y) const;
    [[nodiscard]] std::size_t previous(std::size_t position) const;
    [[nodiscard]] std::size_t next(std::size_t position) const;
    [[nodiscard]] std::vector<Rect> selection(std::size_t first, std::size_t last) const;
    [[nodiscard]] float width() const;
};
} // namespace tajs::ui
