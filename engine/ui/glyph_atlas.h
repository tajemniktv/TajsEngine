#pragma once

#include "engine/ui/tajs_ui.h"

#include <dwrite.h>
#include <wrl/client.h>

#include <cstdint>
#include <map>
#include <tuple>
#include <vector>

namespace tajs::ui {

class GlyphAtlas {
public:
    static constexpr unsigned side = 1024;
    struct Page {
        std::vector<std::uint8_t> coverage = std::vector<std::uint8_t>(side * side);
        unsigned x = 1, y = 1, row = 0;
        unsigned bottom = 0, generation = 0;
    };
    struct GlyphQuad {
        unsigned page;
        Rect bounds;
        Rect uv;
    };

    GlyphAtlas();
    void shape(const DrawCommand &text, float dpi, std::vector<GlyphQuad> &output);
    std::span<const Page> pages() const { return pages_; }

private:
    struct Sink;
    struct Glyph {
        unsigned page = 0;
        RECT offset{};
        Rect uv{};
    };
    using GlyphKey = std::tuple<IDWriteFontFace *, unsigned, float, float>;
    using LayoutKey = std::tuple<std::wstring, float, float, float, bool>;
    const Glyph &glyph(IDWriteFontFace *font, UINT16 index, float em, float dpi);
    void append_run(const DWRITE_GLYPH_RUN &run, float x, float y, float dpi, std::vector<GlyphQuad> &output);

    Microsoft::WRL::ComPtr<IDWriteFactory> dwrite_;
    std::map<std::pair<float, bool>, Microsoft::WRL::ComPtr<IDWriteTextFormat>> formats_;
    std::map<LayoutKey, Microsoft::WRL::ComPtr<IDWriteTextLayout>> layouts_;
    std::map<IDWriteFontFace *, Microsoft::WRL::ComPtr<IDWriteFontFace>> fonts_;
    std::map<GlyphKey, Glyph> glyphs_;
    std::vector<Page> pages_;
};

} // namespace tajs::ui
