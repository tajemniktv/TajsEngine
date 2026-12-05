#include "engine/ui/glyph_atlas.h"
#include "engine/ui/text_layout.h"
#include "engine/graphics/d3d12/device.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <stdexcept>

namespace tajs::ui
    {
    using graphics::check;
    using Microsoft::WRL::ComPtr;

    struct GlyphAtlas::Sink final : IDWriteTextRenderer
        {
        GlyphAtlas &              atlas;
        std::vector <GlyphQuad> & output;
        float                     dpi;
        std::exception_ptr        error;

        Sink(GlyphAtlas & owner, float scale, std::vector <GlyphQuad> & quads) : atlas(owner),
                                                                                 output(quads),
                                                                                 dpi(scale) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID type, void ** result) noexcept override
            {
            if (!result)
                return E_POINTER;
            *result = nullptr;
            if (type != __uuidof(IUnknown) && type != __uuidof(IDWriteTextRenderer) &&
                type != __uuidof(IDWritePixelSnapping))
                return E_NOINTERFACE;
            *result = static_cast <IDWriteTextRenderer *>(this);
            AddRef();
            return S_OK;
            }

    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++references; }
    ULONG STDMETHODCALLTYPE Release() noexcept override { return --references; }

    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void *, BOOL * disabled) noexcept override
            {
            *disabled = FALSE;
            return S_OK;
            }

    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void *, DWRITE_MATRIX * transform) noexcept override
            {
            *transform = {1, 0, 0, 1, 0, 0};
            return S_OK;
            }

    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void *, FLOAT * pixels) noexcept override
            {
            *pixels = dpi;
            return S_OK;
            }

    HRESULT STDMETHODCALLTYPE DrawGlyphRun(
                void *,
                FLOAT x,
                FLOAT y,
                DWRITE_MEASURING_MODE,
                DWRITE_GLYPH_RUN const * run,
                DWRITE_GLYPH_RUN_DESCRIPTION const *,
                IUnknown *
                ) noexcept override
            {
            try
                {
                atlas . append_run(*run, x, y, dpi, output);
                }
            catch (...)
                {
                error = std::current_exception();
                return E_FAIL;
                }
            return S_OK;
            }

    HRESULT STDMETHODCALLTYPE DrawUnderline(void *, FLOAT, FLOAT, DWRITE_UNDERLINE const *, IUnknown *) noexcept override
            {
            return S_OK;
            }

    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void *, FLOAT, FLOAT, DWRITE_STRIKETHROUGH const *, IUnknown *) noexcept override
            {
            return S_OK;
            }

    HRESULT STDMETHODCALLTYPE DrawInlineObject(void *, FLOAT, FLOAT, IDWriteInlineObject *, BOOL, BOOL, IUnknown *) noexcept override
            {
            return S_OK;
            }

        private:
            ULONG references = 1;
        };

    GlyphAtlas::GlyphAtlas() = default;

    const GlyphAtlas::Glyph & GlyphAtlas::glyph(IDWriteFontFace * font, UINT16 index, float em, float dpi)
        {
        const GlyphKey key{font, index, em, dpi};
        if (const auto found = glyphs_ . find(key); found != glyphs_ . end())
            return found -> second;
        fonts_ . try_emplace(font, font);
        Glyph glyph;
        DWRITE_GLYPH_RUN                 single{font, em, 1, &index, nullptr, nullptr, FALSE, 0};
        ComPtr <IDWriteGlyphRunAnalysis> analysis;
        check(
              text_factory() . CreateGlyphRunAnalysis(
                                                      &single,
                                                      dpi,
                                                      nullptr,
                                                      DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC,
                                                      DWRITE_MEASURING_MODE_NATURAL,
                                                      0,
                                                      0,
                                                      analysis . GetAddressOf()
                                                     ),
              "Rasterize UI glyph"
             );
        constexpr auto texture = DWRITE_TEXTURE_CLEARTYPE_3x1;
        check(analysis -> GetAlphaTextureBounds(texture, &glyph . offset), "Measure UI glyph");
        const auto span_x = static_cast <std::int64_t>(glyph . offset . right) - glyph . offset . left;
        const auto span_y = static_cast <std::int64_t>(glyph . offset . bottom) - glyph . offset . top;
        if (span_x <= 0 || span_y <= 0 || span_x > side - 2 || span_y > side - 2)
            {
            return glyphs_ . emplace(key, Glyph{}) . first -> second;
            }
        const auto                width  = static_cast <unsigned>(span_x);
        const auto                height = static_cast <unsigned>(span_y);
        std::vector <std::uint8_t> rgb(width * height * 3);
        check(
              analysis -> CreateAlphaTexture(texture, &glyph . offset, rgb . data(), static_cast <UINT32>(rgb . size())),
              "Read UI glyph coverage"
             );
        if (pages_ . empty())
            pages_ . emplace_back();
        if (auto & page = pages_ . back(); page . x + width + 1 > side)
            {
            page . x   = 1;
            page . y   += page . row + 1;
            page . row = 0;
            }
        if (pages_ . back() . y + height + 1 > side)
            pages_ . emplace_back();
        auto & page  = pages_ . back();
        glyph . page = static_cast <unsigned>(pages_ . size() - 1);
        glyph . uv   = {float(page . x) / side, float(page . y) / side, float(width) / side, float(height) / side};
        for (unsigned y = 0; y < height; ++y)
            {
            for (unsigned x = 0; x < width; ++x)
                {
                const auto pixel                                      = (y * width + x) * 3;
                page . coverage[(page . y + y) * side + page . x + x] =
                        static_cast <std::uint8_t>((unsigned(rgb[pixel]) + rgb[pixel + 1] + rgb[pixel + 2] + 1) / 3);
                }
            }
        page . bottom = std::max(page . bottom, page . y + height + 1);
        ++page . generation;
        page . x   += width + 1;
        page . row = std::max(page . row, height);
        return glyphs_ . emplace(key, glyph) . first -> second;
        }

    void GlyphAtlas::append_run(const DWRITE_GLYPH_RUN & run, float x, float y, float dpi, std::vector <GlyphQuad> & output)
        {
        const bool rtl = (run . bidiLevel & 1) != 0;
        for (UINT32 i = 0; i < run . glyphCount; ++i)
            {
            const auto & entry   = glyph(run . fontFace, run . glyphIndices[i], run . fontEmSize, dpi);
            const float  advance = run . glyphAdvances[i];
            if (rtl)
                x -= advance;
            if (entry . uv . width > 0.0f)
                {
                const auto  offset = run . glyphOffsets ? run . glyphOffsets[i] : DWRITE_GLYPH_OFFSET{};
                const float left   = std::round((x + offset . advanceOffset * (rtl ? -1.0f : 1.0f)) * dpi);
                const float top    = std::round((y - offset . ascenderOffset) * dpi);
                output . push_back(
                                   {
                                   entry . page,
                                   {
                                   (left + entry . offset . left) / dpi,
                                   (top + entry . offset . top) / dpi,
                                   entry . uv . width * side / dpi,
                                   entry . uv . height * side / dpi
                                   },
                                   entry . uv
                                   }
                                  );
                }
            if (!rtl)
                x += advance;
            }
        }

    void GlyphAtlas::shape(const DrawCommand & text, float dpi, std::vector <GlyphQuad> & output)
        {
        output . clear();
        if (text . text . empty() || text . bounds . width <= 0 || text . bounds . height <= 0)
            return;
        if (!std::isfinite(dpi) || dpi <= 0)
            throw std::invalid_argument("UI glyph scale must be positive and finite.");
        const auto layout = text_layout(
                                        text . text,
                                        {text . bounds . width, text . bounds . height},
                                        text . font_size,
                                        text . semibold,
                                        text . font
                                       );
        Sink          sink(*this, dpi, output);
        const HRESULT result = layout -> Draw(nullptr, &sink, text . bounds . x, text . bounds . y);
        if (sink . error)
            std::rethrow_exception(sink . error);
        check(result, "Draw UI glyphs");
        }
    } // namespace tajs::ui
