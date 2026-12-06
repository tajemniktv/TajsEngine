#pragma once

#include "engine/ui/tajs_ui.h"

#include <dwrite.h>
#include <wrl/client.h>

namespace tajs::ui
    {
    struct TextLayoutStats
        {
        std::uint64_t misses      = 0;
        std::uint64_t hits        = 0;
        double        creation_ms = 0;
        };

    IDWriteFactory &                           text_factory();
    Microsoft::WRL::ComPtr <IDWriteTextLayout> text_layout(
            std::wstring_view text,
            Size              size,
            float             font_size,
            bool              semibold = false,
            Font              font     = Font::Interface
            );
    TextLayoutStats text_layout_stats();

    struct TextLine
        {
        Microsoft::WRL::ComPtr <IDWriteTextLayout> layout;
        std::size_t                                length;

        TextLine(std::wstring_view text, float height, float font = 13);
        [[nodiscard]] Rect caret(std::size_t position) const;
        [[nodiscard]] std::size_t hit(float x, float y) const;
        [[nodiscard]] std::size_t previous(std::size_t position) const;
        [[nodiscard]] std::size_t next(std::size_t position) const;
        [[nodiscard]] std::vector <Rect> selection(std::size_t first, std::size_t last) const;
        [[nodiscard]] float width() const;
        };
    } // namespace tajs::ui
