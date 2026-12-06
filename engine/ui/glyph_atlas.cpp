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

        Sink(GlyphAtlas & owner, float const scale, std::vector <GlyphQuad> & quads) : atlas(owner),
                                                                                 output(quads),
                                                                                 dpi(scale) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID type, void ** result) noexcept override
            {
            if (!result)
                {
                return E_POINTER;
                }
            *result = nullptr;
            if (type != __uuidof(IUnknown) && type != __uuidof(IDWriteTextRenderer) &&
                type != __uuidof(IDWritePixelSnapping))
                {
                return E_NOINTERFACE;
                }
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
            *transform = {.m11 = 1.0F, .m12 = 0.0F, .m21 = 0.0F, .m22 = 1.0F, .dx = 0.0F, .dy = 0.0F};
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
            ULONG references = 1UL;
        };

    GlyphAtlas::GlyphAtlas() = default;

    GlyphAtlas::Glyph const & GlyphAtlas::glyph(IDWriteFontFace * font, UINT16 index, float em, float dpi)
        {
        GlyphKey const key{font, index, em, dpi};
        if (auto const found = glyphs_ . find(key); found != glyphs_ . end())
            {
            return found -> second;
            }
        fonts_ . try_emplace(font, font);
        Glyph glyph;
        DWRITE_GLYPH_RUN const           single{
                .fontFace = font,
                .fontEmSize = em,
                .glyphCount = 1U,
                .glyphIndices = &index,
                .glyphAdvances = nullptr,
                .glyphOffsets = nullptr,
                .isSideways = FALSE,
                .bidiLevel = 0U
                };
        ComPtr <IDWriteGlyphRunAnalysis> analysis;
        check(
              text_factory() . CreateGlyphRunAnalysis(
                                                      &single,
                                                      dpi,
                                                      nullptr,
                                                      DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC,
                                                      DWRITE_MEASURING_MODE_NATURAL,
                                                      0.0F,
                                                      0.0F,
                                                      analysis . GetAddressOf()
                                                     ),
              "Rasterize UI glyph"
             );
        constexpr auto texture = DWRITE_TEXTURE_CLEARTYPE_3x1;
        check(analysis -> GetAlphaTextureBounds(texture, &glyph . offset), "Measure UI glyph");
        auto const span_x = static_cast <std::int64_t>(glyph . offset . right) - glyph . offset . left;
        auto const span_y = static_cast <std::int64_t>(glyph . offset . bottom) - glyph . offset . top;
        if (span_x <= 0 || span_y <= 0 || span_x > side - 2U || span_y > side - 2U)
            {
            return glyphs_ . emplace(key, Glyph{}) . first -> second;
            }
        auto const                width  = static_cast <unsigned>(span_x);
        auto const                height = static_cast <unsigned>(span_y);
        std::vector <std::uint8_t> rgb(width * height * 3U);
        check(
              analysis -> CreateAlphaTexture(texture, &glyph . offset, rgb . data(), static_cast <UINT32>(rgb . size())),
              "Read UI glyph coverage"
             );
        if (pages_ . empty())
            {
            pages_ . emplace_back();
            }
        if (auto & page = pages_ . back(); page . x + width + 1U > side)
            {
            page . x   = 1U;
            page . y   += page . row + 1U;
            page . row = 0U;
            }
        if (pages_ . back() . y + height + 1U > side)
            {
            pages_ . emplace_back();
            }
        auto & page  = pages_ . back();
        glyph . page = static_cast <unsigned>(pages_ . size() - 1ULL);
        constexpr auto atlas_side = static_cast <float>(side);
        glyph . uv   = {
                        .x = static_cast <float>(page . x) / atlas_side,
                        .y = static_cast <float>(page . y) / atlas_side,
                        .width = static_cast <float>(width) / atlas_side,
                        .height = static_cast <float>(height) / atlas_side
                        };
        for (unsigned y = 0U; y < height; ++y)
            {
            for (unsigned x = 0U; x < width; ++x)
                {
                auto const pixel    = (y * width + x) * 3U;
                auto const coverage = (rgb[pixel] + rgb[pixel + 1U] + rgb[pixel + 2U] + 1) / 3;
                page . coverage[(page . y + y) * side + page . x + x] =
                        static_cast <std::uint8_t>(coverage);
                }
            }
        page . bottom = std::max(page . bottom, page . y + height + 1U);
        ++page . generation;
        page . x   += width + 1U;
        page . row = std::max(page . row, height);
        return glyphs_ . emplace(key, glyph) . first -> second;
        }

    void GlyphAtlas::append_run(DWRITE_GLYPH_RUN const & run, float x, float const y, float const dpi, std::vector <GlyphQuad> & output)
        {
        bool const rtl = (run . bidiLevel & 1U) != 0U;
        for (UINT32 i = 0U; i < run . glyphCount; ++i)
            {
            auto const & entry   = glyph(run . fontFace, run . glyphIndices[i], run . fontEmSize, dpi);
            float const  advance = run . glyphAdvances[i];
            if (rtl)
                {
                x -= advance;
                }
            if (entry . uv . width > 0.0F)
                {
                auto const  offset = run . glyphOffsets ? run . glyphOffsets[i] : DWRITE_GLYPH_OFFSET{};
                float const left   = std::round((x + offset . advanceOffset * (rtl ? -1.0F : 1.0F)) * dpi);
                float const top    = std::round((y - offset . ascenderOffset) * dpi);
                output . push_back(
                                   {
                                   .page = entry . page,
                                   .bounds = {
                                   .x = (left + static_cast <float>(entry . offset . left)) / dpi,
                                   .y = (top + static_cast <float>(entry . offset . top)) / dpi,
                                   .width = entry . uv . width * static_cast <float>(side) / dpi,
                                   .height = entry . uv . height * static_cast <float>(side) / dpi
                                   },
                                   .uv = entry . uv
                                   }
                                  );
                }
            if (!rtl)
                {
                x += advance;
                }
            }
        }

    void GlyphAtlas::shape(DrawCommand const & text, float const dpi, std::vector <GlyphQuad> & output)
        {
        output . clear();
        if (text . text . empty() || text . bounds . width <= 0.0F || text . bounds . height <= 0.0F)
            {
            return;
            }
        if (!std::isfinite(dpi) || dpi <= 0.0F)
            {
            throw std::invalid_argument("UI glyph scale must be positive and finite.");
            }
        auto const layout = text_layout(
                                        text . text,
                                        {.width = text . bounds . width, .height = text . bounds . height},
                                        text . font_size,
                                        text . semibold,
                                        text . font
                                       );
        Sink          sink(*this, dpi, output);
        HRESULT const result = layout -> Draw(nullptr, &sink, text . bounds . x, text . bounds . y);
        if (sink . error)
            {
            std::rethrow_exception(sink . error);
            }
        check(result, "Draw UI glyphs");
        }
    } // namespace tajs::ui
