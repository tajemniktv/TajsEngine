#pragma once

#include "engine/ui/tajs_ui.h"

#include <dwrite.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <span>
#include <tuple>
#include <vector>

namespace tajs::ui {
class GlyphAtlas {
public:
    static constexpr unsigned    side = 1024;
    static constexpr std::size_t default_page_budget = 32ULL;

    struct Page {
        std::vector<std::uint8_t> coverage = std::vector<std::uint8_t>(side * side);
        unsigned                  x = 1, y = 1, row = 0;
        unsigned                  bottom = 0, generation = 0;
        std::uint64_t             epoch = 1;
        std::uint64_t             last_used_record = 0;
    };

    struct GlyphQuad {
        unsigned page = 0U;
        Rect     bounds;
        Rect     uv;
    };

    GlyphAtlas();
    void set_page_budget(std::size_t max_pages);
    [[nodiscard]] std::size_t page_budget() const noexcept { return page_budget_; }
    // Call only between complete frame records, never mid-record while building quads.
    void begin_record();
    void shape(DrawCommand const& text, float dpi, std::vector<GlyphQuad>& output);
    [[nodiscard]] std::span<Page const> pages() const { return pages_; }
    [[nodiscard]] std::size_t glyph_count() const { return glyphs_.size(); }
    [[nodiscard]] std::size_t active_faces() const { return fonts_.size(); }
    [[nodiscard]] std::uint64_t page_evictions() const noexcept { return page_evictions_; }

private:
    struct Sink;

    struct Glyph {
        unsigned page = 0;
        bool     has_coverage = false;
        RECT     offset{};
        Rect     uv{};
    };

    using GlyphKey = std::tuple<IDWriteFontFace*, unsigned, float, float>;
    Glyph const& glyph(IDWriteFontFace* font, UINT16 index, float em, float dpi);
    void append_run(DWRITE_GLYPH_RUN const& run, float x, float y, float dpi, std::vector<GlyphQuad>& output);
    unsigned allocate_or_reuse_page();
    void prune_unused_faces();

    std::map<IDWriteFontFace*, Microsoft::WRL::ComPtr<IDWriteFontFace>> fonts_;
    std::map<GlyphKey, Glyph>                                           glyphs_;
    std::vector<Page>                                                   pages_;
    std::size_t                                                         page_budget_ = default_page_budget;
    std::uint64_t                                                       current_record_ = 1ULL;
    std::uint64_t                                                       page_evictions_ = 0ULL;
};
} // namespace tajs::ui
