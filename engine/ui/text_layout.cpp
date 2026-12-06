#include "engine/ui/text_layout.h"
#include "engine/graphics/d3d12/device.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>
#include <stdexcept>
#include <tuple>

namespace tajs::ui
    {
    namespace
        {
        using Microsoft::WRL::ComPtr;
        using graphics::check;
        using LayoutKey = std::tuple <std::wstring, float, float, float, bool, Font>;

        struct Cache
            {
            ComPtr <IDWriteFactory>                                               factory;
            std::map <std::tuple <float, bool, Font>, ComPtr <IDWriteTextFormat>> formats;
            std::map <LayoutKey, ComPtr <IDWriteTextLayout>>                      layouts;
            TextLayoutStats                                                       stats;
            wchar_t const *                                                       symbol_family = L"Segoe MDL2 Assets";

            Cache()
                {
                check(
                      DWriteCreateFactory(
                                          DWRITE_FACTORY_TYPE_SHARED,
                                          __uuidof(IDWriteFactory),
                                          reinterpret_cast <IUnknown **>(factory . GetAddressOf())
                                         ),
                      "Initialize DirectWrite"
                     );
                ComPtr <IDWriteFontCollection> fonts;
                UINT32                         index      = 0U;
                BOOL                           has_fluent = FALSE;
                if (SUCCEEDED(factory -> GetSystemFontCollection(fonts . GetAddressOf())) &&
                    SUCCEEDED(fonts -> FindFamilyName(L"Segoe Fluent Icons", &index, &has_fluent)) && has_fluent)
                    {
                    symbol_family = L"Segoe Fluent Icons";
                    }
                }
            };

        Cache & cache()
            {
            thread_local Cache value;
            return value;
            }

        std::vector <DWRITE_CLUSTER_METRICS> clusters(IDWriteTextLayout & layout, std::size_t const maximum)
            {
            if (!maximum)
                {
                return {};
                }
            std::vector <DWRITE_CLUSTER_METRICS> values(maximum);
            UINT32                               count = 0U;
            check(layout . GetClusterMetrics(values . data(), static_cast <UINT32>(values . size()), &count), "Read text clusters");
            values . resize(count);
            return values;
            }
        }

    IDWriteFactory & text_factory() { return *cache() . factory . Get(); }
    TextLayoutStats  text_layout_stats() { return cache() . stats; }

    ComPtr <IDWriteTextLayout> text_layout(std::wstring_view const text, Size size, float font_size, bool semibold, Font font)
        {
        if (!std::isfinite(font_size) || font_size <= 0.0F)
            {
            throw std::invalid_argument("UI font size must be positive and finite.");
            }
        if (text . size() > std::numeric_limits <UINT32>::max())
            {
            throw std::length_error("UI text is too long for DirectWrite.");
            }

        auto &    data = cache();
        LayoutKey key{std::wstring(text), std::max(1.F, size . width), std::max(1.F, size . height), font_size, semibold, font};
        if (auto const found = data . layouts . find(key); found != data . layouts . end())
            {
            ++data . stats . hits;
            return found -> second;
            }
        auto const begin = std::chrono::steady_clock::now();
        if (data . layouts . size() >= 1024ULL)
            {
            data . layouts . clear();
            }
        auto const format_key = std::tuple{font_size, semibold, font};
        auto       format     = data . formats . find(format_key);
        if (format == data . formats . end())
            {
            ComPtr <IDWriteTextFormat> created;
            check(
                  data . factory -> CreateTextFormat(
                                                     font == Font::Symbol ? data . symbol_family : L"Segoe UI",
                                                     nullptr,
                                                     semibold ? DWRITE_FONT_WEIGHT_SEMI_BOLD : DWRITE_FONT_WEIGHT_NORMAL,
                                                     DWRITE_FONT_STYLE_NORMAL,
                                                     DWRITE_FONT_STRETCH_NORMAL,
                                                     font_size,
                                                     L"",
                                                     created . GetAddressOf()
                                                    ),
                  "Create UI text format"
                 );
            check(created -> SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP), "Set UI text wrapping");
            check(created -> SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER), "Set UI paragraph alignment");
            if (font == Font::Symbol)
                {
                check(created -> SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER), "Center UI symbols");
                }
            format = data . formats . emplace(format_key, std::move(created)) . first;
            }
        ComPtr <IDWriteTextLayout> layout;
        check(
              data . factory -> CreateTextLayout(
                                                 text . data() ? text . data() : L"",
                                                 static_cast <UINT32>(text . size()),
                                                 format -> second . Get(),
                                                 std::get < 1 > (key),
                                                 std::get < 2 > (key),
                                                 layout . GetAddressOf()
                                                ),
              "Shape UI text"
             );
        for (wchar_t const character : text)
            {
            WORD direction = 0;
            if (!GetStringTypeW(CT_CTYPE2, &character, 1, &direction))
                {
                continue;
                }
            if (direction == C2_LEFTTORIGHT)
                {
                break;
                }
            if (direction == C2_RIGHTTOLEFT)
                {
                check(layout -> SetReadingDirection(DWRITE_READING_DIRECTION_RIGHT_TO_LEFT), "Set right-to-left UI reading direction");
                // Edit lines use a wide shaping box and scroll it explicitly. Keep
                // right-to-left paragraphs on the same physical text origin.
                check(layout -> SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING), "Align right-to-left UI text");
                break;
                }
            }
        DWRITE_TEXT_METRICS shaped{};
        check(layout -> GetMetrics(&shaped), "Measure shaped UI text");
        ++data . stats . misses;
        data . stats . creation_ms += std::chrono::duration <double, std::milli>(std::chrono::steady_clock::now() - begin) . count();
        return data . layouts . emplace(std::move(key), std::move(layout)) . first -> second;
        }

    TextLine::TextLine(std::wstring_view const text, float const height, float const font)
        : layout(text_layout(text, {.width = 65536.0F, .height = height}, font)),
          length(text . size()) {}

    Rect TextLine::caret(std::size_t const position) const
        {
        DWRITE_HIT_TEST_METRICS metrics{};
        FLOAT                   x      = 0.0F, y = 0.0F;
        bool const              at_end = position >= length && length != 0ULL;
        auto const              index  = static_cast <UINT32>(at_end ? length - 1ULL : std::min(length, position));
        check(layout -> HitTestTextPosition(index, at_end, &x, &y, &metrics), "Locate text caret");
        return {.x = x, .y = y, .width = 1.0F, .height = metrics . height};
        }

    std::size_t TextLine::hit(float const x, float const y) const
        {
        BOOL                    trailing = FALSE, inside = FALSE;
        DWRITE_HIT_TEST_METRICS metrics{};
        check(layout -> HitTestPoint(x, y, &trailing, &inside, &metrics), "Hit-test text");
        return std::min(length, static_cast <std::size_t>(metrics . textPosition) + (trailing ? metrics . length : 0U));
        }

    std::size_t TextLine::previous(std::size_t const position) const
        {
        std::size_t start = 0ULL;
        for (auto const & cluster : clusters(*layout . Get(), length))
            {
            if (start + cluster . length >= position)
                {
                return start;
                }
            start += cluster . length;
            }
        return start;
        }

    std::size_t TextLine::next(std::size_t const position) const
        {
        std::size_t end = 0ULL;
        for (auto const & cluster : clusters(*layout . Get(), length))
            {
            end += cluster . length;
            if (end > position)
                {
                return end;
                }
            }
        return length;
        }

    std::vector <Rect> TextLine::selection(std::size_t const first, std::size_t const last) const
        {
        if (last <= first)
            {
            return {};
            }
        std::vector <DWRITE_HIT_TEST_METRICS> metrics;
        UINT32                                count       = 0U;
        auto const                            start       = static_cast <UINT32>(first);
        auto const                            extent      = static_cast <UINT32>(last - first);
        auto const                            size_result = layout -> HitTestTextRange(start, extent, 0.0F, 0.0F, nullptr, 0U, &count);
        if (size_result != E_NOT_SUFFICIENT_BUFFER)
            {
            check(size_result, "Measure text-selection rectangles");
            }
        if (!count)
            {
            return {};
            }
        metrics . resize(count);
        check(layout -> HitTestTextRange(start, extent, 0.0F, 0.0F, metrics . data(), count, &count), "Locate text-selection rectangles");
        std::vector <Rect> result;
        for (auto const & metric : metrics)
            {
            result . push_back({.x = metric . left, .y = metric . top, .width = metric . width, .height = metric . height});
            }
        return result;
        }

    float TextLine::width() const
        {
        DWRITE_TEXT_METRICS metrics{};
        check(layout -> GetMetrics(&metrics), "Measure UI text");
        return metrics . widthIncludingTrailingWhitespace;
        }
    } // namespace tajs::ui
