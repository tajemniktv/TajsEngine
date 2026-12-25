#include "engine/ui/glyph_atlas.h"
#include "engine/ui/text_layout.h"
#include "engine/graphics/d3d12/device.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <set>
#include <stdexcept>

namespace tajs::ui {
using graphics::check;
using Microsoft::WRL::ComPtr;

struct GlyphAtlas::Sink final : IDWriteTextRenderer {
    GlyphAtlas&             atlas;
    std::vector<GlyphQuad>& output;
    float                   dpi;
    std::exception_ptr      error;

    Sink(GlyphAtlas& owner, float const scale, std::vector<GlyphQuad>& quads) : atlas(owner), output(quads), dpi(scale) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID type, void** result) noexcept override {
        if (!result) {
            return E_POINTER;
        }
        *result = nullptr;
        if (type != __uuidof(IUnknown) && type != __uuidof(IDWriteTextRenderer) && type != __uuidof(IDWritePixelSnapping)) {
            return E_NOINTERFACE;
        }
        *result = static_cast<IDWriteTextRenderer*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++references; }
    ULONG STDMETHODCALLTYPE Release() noexcept override { return --references; }

    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* disabled) noexcept override {
        *disabled = FALSE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* transform) noexcept override {
        *transform = {.m11 = 1.0F, .m12 = 0.0F, .m21 = 0.0F, .m22 = 1.0F, .dx = 0.0F, .dy = 0.0F};
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* pixels) noexcept override {
        *pixels = dpi;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT x, FLOAT y, DWRITE_MEASURING_MODE, DWRITE_GLYPH_RUN const* run,
                                           DWRITE_GLYPH_RUN_DESCRIPTION const*, IUnknown*) noexcept override {
        try {
            atlas.append_run(*run, x, y, dpi, output);
        } catch (...) {
            error = std::current_exception();
            return E_FAIL;
        }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, DWRITE_UNDERLINE const*, IUnknown*) noexcept override { return S_OK; }

    HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, DWRITE_STRIKETHROUGH const*, IUnknown*) noexcept override {
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DrawInlineObject(void* context, FLOAT x, FLOAT y, IDWriteInlineObject* object, BOOL sideways,
                                               BOOL right_to_left, IUnknown* effect) noexcept override {
        return object->Draw(context, this, x, y, sideways, right_to_left, effect);
    }

private:
    ULONG references = 1UL;
};

GlyphAtlas::GlyphAtlas() = default;

void GlyphAtlas::set_page_budget(std::size_t max_pages) { page_budget_ = std::max<std::size_t>(1ULL, max_pages); }

void GlyphAtlas::begin_record() {
    ++current_record_;
    if (pages_.size() <= page_budget_) {
        return;
    }
    // Retire cold pages whose glyphs were not referenced in the immediately preceding record.
    bool pruned = false;
    for (std::size_t p = 0ULL; p < pages_.size(); ++p) {
        auto& page = pages_[p];
        if (page.bottom > 0U && page.last_used_record + 1ULL < current_record_) {
            for (auto it = glyphs_.begin(); it != glyphs_.end();) {
                if (it->second.has_coverage && it->second.page == p) {
                    it = glyphs_.erase(it);
                } else {
                    ++it;
                }
            }
            std::ranges::fill(page.coverage, std::uint8_t{0});
            page.x = 1U;
            page.y = 1U;
            page.row = 0U;
            page.bottom = 0U;
            page.generation = 0U;
            ++page.epoch;
            page.last_used_record = 0ULL;
            ++page_evictions_;
            pruned = true;
        }
    }
    if (pruned) {
        prune_unused_faces();
    }
}

void GlyphAtlas::prune_unused_faces() {
    std::set<IDWriteFontFace*> referenced;
    for (auto const& [key, _] : glyphs_) {
        referenced.insert(std::get<0>(key));
    }
    for (auto it = fonts_.begin(); it != fonts_.end();) {
        if (!referenced.contains(it->first)) {
            it = fonts_.erase(it);
        } else {
            ++it;
        }
    }
}

unsigned GlyphAtlas::allocate_or_reuse_page() {
    // First prefer an already-empty page slot.
    for (std::size_t i = 0ULL; i < pages_.size(); ++i) {
        if (pages_[i].bottom == 0U && pages_[i].x == 1U && pages_[i].y == 1U) {
            pages_[i].last_used_record = current_record_;
            return static_cast<unsigned>(i);
        }
    }
    if (pages_.size() < page_budget_) {
        pages_.emplace_back();
        pages_.back().last_used_record = current_record_;
        return static_cast<unsigned>(pages_.size() - 1ULL);
    }
    // Find the coldest page not used in the current record! Never evict a page used in `current_record_`.
    std::optional<std::size_t> coldest;
    for (std::size_t i = 0ULL; i < pages_.size(); ++i) {
        if (pages_[i].last_used_record < current_record_) {
            if (!coldest || pages_[i].last_used_record < pages_[*coldest].last_used_record) {
                coldest = i;
            }
        }
    }
    if (coldest) {
        auto const idx = *coldest;
        auto&      page = pages_[idx];
        for (auto it = glyphs_.begin(); it != glyphs_.end();) {
            if (it->second.has_coverage && it->second.page == idx) {
                it = glyphs_.erase(it);
            } else {
                ++it;
            }
        }
        prune_unused_faces();
        std::ranges::fill(page.coverage, std::uint8_t{0});
        page.x = 1U;
        page.y = 1U;
        page.row = 0U;
        page.bottom = 0U;
        page.generation = 0U;
        ++page.epoch;
        page.last_used_record = current_record_;
        ++page_evictions_;
        return static_cast<unsigned>(idx);
    }
    // Every page within the soft budget is actively referenced by this single record; grow up to hard ceiling.
    pages_.emplace_back();
    pages_.back().last_used_record = current_record_;
    return static_cast<unsigned>(pages_.size() - 1ULL);
}

GlyphAtlas::Glyph const& GlyphAtlas::glyph(IDWriteFontFace* font, UINT16 index, float em, float dpi) {
    GlyphKey const key{font, index, em, dpi};
    if (auto const found = glyphs_.find(key); found != glyphs_.end()) {
        if (found->second.has_coverage && found->second.page < pages_.size()) {
            pages_[found->second.page].last_used_record = current_record_;
        }
        return found->second;
    }
    fonts_.try_emplace(font, font);
    Glyph                           glyph;
    DWRITE_GLYPH_RUN const          single{.fontFace = font,
                                           .fontEmSize = em,
                                           .glyphCount = 1U,
                                           .glyphIndices = &index,
                                           .glyphAdvances = nullptr,
                                           .glyphOffsets = nullptr,
                                           .isSideways = FALSE,
                                           .bidiLevel = 0U};
    ComPtr<IDWriteGlyphRunAnalysis> analysis;
    check(text_factory().CreateGlyphRunAnalysis(&single, dpi, nullptr, DWRITE_RENDERING_MODE_NATURAL_SYMMETRIC,
                                                DWRITE_MEASURING_MODE_NATURAL, 0.0F, 0.0F, analysis.GetAddressOf()),
          "Rasterize UI glyph");
    constexpr auto texture = DWRITE_TEXTURE_CLEARTYPE_3x1;
    check(analysis->GetAlphaTextureBounds(texture, &glyph.offset), "Measure UI glyph");
    auto const span_x = static_cast<std::int64_t>(glyph.offset.right) - glyph.offset.left;
    auto const span_y = static_cast<std::int64_t>(glyph.offset.bottom) - glyph.offset.top;
    if (span_x <= 0 || span_y <= 0 || span_x > side - 2U || span_y > side - 2U) {
        return glyphs_.emplace(key, Glyph{}).first->second;
    }
    auto const                width = static_cast<unsigned>(span_x);
    auto const                height = static_cast<unsigned>(span_y);
    std::vector<std::uint8_t> rgb(width * height * 3U);
    check(analysis->CreateAlphaTexture(texture, &glyph.offset, rgb.data(), static_cast<UINT32>(rgb.size())), "Read UI glyph coverage");

    std::optional<unsigned> chosen_page;
    for (std::size_t i = 0ULL; i < pages_.size(); ++i) {
        auto& candidate = pages_[i];
        if (candidate.bottom == 0U && candidate.x == 1U && candidate.y == 1U) {
            continue;
        }
        unsigned next_x = candidate.x;
        unsigned next_y = candidate.y;
        unsigned next_row = candidate.row;
        if (next_x + width + 1U > side) {
            next_x = 1U;
            next_y += next_row + 1U;
            next_row = 0U;
        }
        if (next_y + height + 1U <= side) {
            candidate.x = next_x;
            candidate.y = next_y;
            candidate.row = next_row;
            chosen_page = static_cast<unsigned>(i);
            break;
        }
    }
    if (!chosen_page) {
        chosen_page = allocate_or_reuse_page();
    }

    auto& page = pages_[*chosen_page];
    page.last_used_record = current_record_;
    glyph.page = *chosen_page;
    glyph.has_coverage = true;
    constexpr auto atlas_side = static_cast<float>(side);
    glyph.uv = {.x = static_cast<float>(page.x) / atlas_side,
                .y = static_cast<float>(page.y) / atlas_side,
                .width = static_cast<float>(width) / atlas_side,
                .height = static_cast<float>(height) / atlas_side};
    for (unsigned y = 0U; y < height; ++y) {
        for (unsigned x = 0U; x < width; ++x) {
            auto const pixel = (y * width + x) * 3U;
            auto const coverage = (rgb[pixel] + rgb[pixel + 1U] + rgb[pixel + 2U] + 1) / 3;
            page.coverage[(page.y + y) * side + page.x + x] = static_cast<std::uint8_t>(coverage);
        }
    }
    page.bottom = std::max(page.bottom, page.y + height + 1U);
    ++page.generation;
    page.x += width + 1U;
    page.row = std::max(page.row, height);
    return glyphs_.emplace(key, glyph).first->second;
}

void GlyphAtlas::append_run(DWRITE_GLYPH_RUN const& run, float x, float const y, float const dpi, std::vector<GlyphQuad>& output) {
    bool const rtl = (run.bidiLevel & 1U) != 0U;
    for (UINT32 i = 0U; i < run.glyphCount; ++i) {
        auto const& entry = glyph(run.fontFace, run.glyphIndices[i], run.fontEmSize, dpi);
        float const advance = run.glyphAdvances[i];
        if (rtl) {
            x -= advance;
        }
        if (entry.uv.width > 0.0F) {
            auto const  offset = run.glyphOffsets ? run.glyphOffsets[i] : DWRITE_GLYPH_OFFSET{};
            float const left = std::round((x + offset.advanceOffset * (rtl ? -1.0F : 1.0F)) * dpi);
            float const top = std::round((y - offset.ascenderOffset) * dpi);
            output.push_back({.page = entry.page,
                              .bounds = {.x = (left + static_cast<float>(entry.offset.left)) / dpi,
                                         .y = (top + static_cast<float>(entry.offset.top)) / dpi,
                                         .width = entry.uv.width * static_cast<float>(side) / dpi,
                                         .height = entry.uv.height * static_cast<float>(side) / dpi},
                              .uv = entry.uv});
        }
        if (!rtl) {
            x += advance;
        }
    }
}

void GlyphAtlas::shape(DrawCommand const& text, float const dpi, std::vector<GlyphQuad>& output) {
    output.clear();
    if (text.text.empty() || text.bounds.width <= 0.0F || text.bounds.height <= 0.0F) {
        return;
    }
    if (!std::isfinite(dpi) || dpi <= 0.0F) {
        throw std::invalid_argument("UI glyph scale must be positive and finite.");
    }
    auto const    layout = text_layout(text.text, {.width = text.bounds.width, .height = text.bounds.height}, text.text_request);
    Sink          sink(*this, dpi, output);
    HRESULT const result = layout->Draw(nullptr, &sink, text.bounds.x, text.bounds.y);
    if (sink.error) {
        std::rethrow_exception(sink.error);
    }
    check(result, "Draw UI glyphs");
}
} // namespace tajs::ui
