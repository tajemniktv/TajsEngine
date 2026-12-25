#include "engine/ui/text_layout.h"
#include "engine/ui/dwrite_catalog.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cwctype>
#include <exception>
#include <format>
#include <limits>
#include <list>
#include <ranges>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace tajs::ui {
namespace {
using Microsoft::WRL::ComPtr;

constexpr std::size_t max_cached_formats = 128ULL;
constexpr std::size_t max_cached_layouts = 1024ULL;
constexpr std::size_t max_cached_string_bytes = 2ULL * 1024ULL * 1024ULL;
constexpr float       max_layout_dimension = 1.0e7F;

void check(HRESULT result, std::string_view operation) {
    if (FAILED(result)) {
        throw std::runtime_error(std::format("{} failed (HRESULT 0x{:08X}).", operation, static_cast<unsigned>(result)));
    }
}

bool equals_ignore_case(std::wstring_view a, std::wstring_view b) {
    return a.size() == b.size() &&
           std::ranges::equal(a, b, [](wchar_t lhs, wchar_t rhs) { return std::towlower(lhs) == std::towlower(rhs); });
}

std::wstring localized_name(IDWriteLocalizedStrings* strings) {
    if (!strings || strings->GetCount() == 0U) {
        return {};
    }
    UINT32 index = 0U;
    BOOL   exists = FALSE;
    if (FAILED(strings->FindLocaleName(L"en-us", &index, &exists)) || !exists) {
        index = 0U;
    }
    UINT32 length = 0U;
    if (FAILED(strings->GetStringLength(index, &length))) {
        return {};
    }
    std::wstring value(static_cast<std::size_t>(length) + 1ULL, L'\0');
    if (FAILED(strings->GetString(index, value.data(), length + 1U))) {
        return {};
    }
    value.resize(length);
    return value;
}

std::size_t hash_combine(std::size_t seed, std::size_t value) noexcept {
    return seed ^ (value + 0x9e3779b97f4a7c15ULL + (seed << 6U) + (seed >> 2U));
}

struct FormatKey {
    std::uint64_t               catalog_generation = 0;
    std::shared_ptr<void const> catalog_owner{};
    FamilySlot                  slot = FamilySlot::Interface;
    std::wstring                effective_family{};
    FamilyModel                 family_model = FamilyModel::Typographic;
    float                       effective_em_dip = 13.F;
    unsigned                    effective_weight = 400U;
    unsigned                    effective_stretch = 5U;
    OpticalMode                 optical_mode = OpticalMode::Default;
    std::optional<float>        fixed_optical_points{};
    std::vector<AxisValue>      effective_axes{};
    std::vector<ScriptFallback> script_fallbacks{};
    std::wstring                locale{};
    bool                        center_symbol = false;

    [[nodiscard]] static FormatKey from_style(ResolvedTextStyle const& s) {
        return {.catalog_generation = s.catalog_generation,
                .catalog_owner = s.catalog_owner,
                .slot = s.slot,
                .effective_family = s.effective_family,
                .family_model = s.family_model,
                .effective_em_dip = s.effective_em_dip,
                .effective_weight = s.effective_weight,
                .effective_stretch = s.effective_stretch,
                .optical_mode = s.optical_mode,
                .fixed_optical_points = s.fixed_optical_points,
                .effective_axes = s.effective_axes,
                .script_fallbacks = s.script_fallbacks,
                .locale = s.locale,
                .center_symbol = s.center_symbol};
    }

    bool operator==(FormatKey const& other) const noexcept {
        return catalog_generation == other.catalog_generation && slot == other.slot && effective_family == other.effective_family &&
               family_model == other.family_model && effective_em_dip == other.effective_em_dip &&
               effective_weight == other.effective_weight && effective_stretch == other.effective_stretch &&
               optical_mode == other.optical_mode && fixed_optical_points == other.fixed_optical_points &&
               effective_axes == other.effective_axes && script_fallbacks == other.script_fallbacks && locale == other.locale &&
               center_symbol == other.center_symbol;
    }
};

struct FormatKeyHash {
    std::size_t operator()(FormatKey const& k) const noexcept {
        std::size_t h = std::hash<std::uint64_t>{}(k.catalog_generation);
        h = hash_combine(h, static_cast<std::size_t>(k.slot));
        h = hash_combine(h, std::hash<std::wstring>{}(k.effective_family));
        h = hash_combine(h, static_cast<std::size_t>(k.family_model));
        h = hash_combine(h, std::hash<float>{}(k.effective_em_dip));
        h = hash_combine(h, std::hash<unsigned>{}(k.effective_weight));
        h = hash_combine(h, std::hash<unsigned>{}(k.effective_stretch));
        h = hash_combine(h, static_cast<std::size_t>(k.optical_mode));
        if (k.fixed_optical_points) {
            h = hash_combine(h, std::hash<float>{}(*k.fixed_optical_points));
        }
        for (auto const& axis : k.effective_axes) {
            h = hash_combine(h, axis.tag);
            h = hash_combine(h, std::hash<float>{}(axis.value));
        }
        h = hash_combine(h, k.center_symbol ? 1U : 0U);
        h = hash_combine(h, std::hash<std::wstring>{}(k.locale));
        return h;
    }
};

struct LayoutKey {
    FormatKey                     format{};
    std::wstring                  text{};
    float                         width = 1.F;
    float                         height = 1.F;
    TextOverflow                  overflow = TextOverflow::Clip;
    ParagraphDirection            direction = ParagraphDirection::Auto;
    std::optional<TextAlign>      text_align{};
    std::optional<ParagraphAlign> paragraph_align{};

    bool operator==(LayoutKey const&) const = default;
};

struct LayoutKeyHash {
    std::size_t operator()(LayoutKey const& k) const noexcept {
        std::size_t h = FormatKeyHash{}(k.format);
        h = hash_combine(h, std::hash<std::wstring>{}(k.text));
        h = hash_combine(h, std::hash<float>{}(k.width));
        h = hash_combine(h, std::hash<float>{}(k.height));
        h = hash_combine(h, static_cast<std::size_t>(k.overflow));
        h = hash_combine(h, static_cast<std::size_t>(k.direction));
        if (k.text_align) {
            h = hash_combine(h, static_cast<std::size_t>(*k.text_align) + 1U);
        }
        if (k.paragraph_align) {
            h = hash_combine(h, static_cast<std::size_t>(*k.paragraph_align) + 1U);
        }
        return h;
    }
};

struct ThreadLayoutCache {
    struct FormatEntry {
        FormatKey                 key;
        ComPtr<IDWriteTextFormat> format;
    };
    struct LayoutEntry {
        LayoutKey                 key;
        ComPtr<IDWriteTextLayout> layout;
        std::size_t               string_bytes = 0;
    };

    using FormatList = std::list<FormatEntry>;
    using LayoutList = std::list<LayoutEntry>;

    FormatList                                                         format_lru;
    std::unordered_map<FormatKey, FormatList::iterator, FormatKeyHash> formats;

    LayoutList                                                         layout_lru;
    std::unordered_map<LayoutKey, LayoutList::iterator, LayoutKeyHash> layouts;
    std::size_t                                                        retained_bytes = 0;
    TextLayoutStats                                                    stats{};

    ComPtr<IDWriteTextFormat> acquire_format(FormatKey const& key) {
        if (auto const found = formats.find(key); found != formats.end()) {
            format_lru.splice(format_lru.begin(), format_lru, found->second);
            ++stats.format_hits;
            return found->second->format;
        }

        auto const* snap = static_cast<DWriteCatalogSnapshot const*>(key.catalog_owner.get());
        auto        live = snap ? nullptr : current_dwrite_catalog();
        if (!snap) {
            snap = live.get();
        }

        ComPtr<IDWriteTextFormat> created;
        bool const use_axis_api = snap && snap->factory6 && snap->typographic && key.family_model == FamilyModel::Typographic;
        if (use_axis_api) {
            std::vector<DWRITE_FONT_AXIS_VALUE> axes;
            axes.reserve(4ULL + key.effective_axes.size());
            axes.push_back({.axisTag = DWRITE_FONT_AXIS_TAG_WEIGHT, .value = static_cast<float>(key.effective_weight)});
            axes.push_back({.axisTag = DWRITE_FONT_AXIS_TAG_ITALIC, .value = 0.F});
            axes.push_back({.axisTag = DWRITE_FONT_AXIS_TAG_SLANT, .value = 0.F});
            if (key.optical_mode == OpticalMode::Fixed && key.fixed_optical_points) {
                axes.push_back({.axisTag = DWRITE_FONT_AXIS_TAG_OPTICAL_SIZE, .value = *key.fixed_optical_points});
            }
            for (auto const& axis : key.effective_axes) {
                axes.push_back({.axisTag = static_cast<DWRITE_FONT_AXIS_TAG>(axis.tag), .value = axis.value});
            }
            ComPtr<IDWriteTextFormat3> format3;
            HRESULT const hr = snap->factory6->CreateTextFormat(key.effective_family.c_str(), snap->typographic.Get(), axes.data(),
                                                                static_cast<UINT32>(axes.size()), key.effective_em_dip, key.locale.c_str(),
                                                                format3.GetAddressOf());
            if (SUCCEEDED(hr) && format3) {
                check(format3->SetAutomaticFontAxes(key.optical_mode == OpticalMode::Auto ? DWRITE_AUTOMATIC_FONT_AXES_OPTICAL_SIZE
                                                                                          : DWRITE_AUTOMATIC_FONT_AXES_NONE),
                      "Configure UI optical font axes");
                created = std::move(format3);
            }
        }
        if (!created) {
            IDWriteFactory&        factory = snap && snap->factory ? *snap->factory.Get() : shared_dwrite_factory();
            IDWriteFontCollection* col = snap ? snap->legacy.Get() : nullptr;
            auto const             weight = static_cast<DWRITE_FONT_WEIGHT>(std::clamp(key.effective_weight, 1U, 999U));
            auto const             stretch = static_cast<DWRITE_FONT_STRETCH>(std::clamp(key.effective_stretch, 1U, 9U));
            check(factory.CreateTextFormat(key.effective_family.c_str(), col, weight, DWRITE_FONT_STYLE_NORMAL, stretch,
                                           key.effective_em_dip, key.locale.c_str(), created.GetAddressOf()),
                  "Create UI text format");
        }

        if (!key.script_fallbacks.empty()) {
            ComPtr<IDWriteFactory2>    factory2;
            ComPtr<IDWriteTextFormat1> format1;
            if (SUCCEEDED(shared_dwrite_factory().QueryInterface(IID_PPV_ARGS(factory2.GetAddressOf()))) && factory2 &&
                SUCCEEDED(created.As(&format1)) && format1) {
                ComPtr<IDWriteFontFallbackBuilder> builder;
                if (SUCCEEDED(factory2->CreateFontFallbackBuilder(builder.GetAddressOf())) && builder) {
                    IDWriteFontCollection* col = snap && snap->typographic ? static_cast<IDWriteFontCollection*>(snap->typographic.Get())
                                                 : snap                    ? snap->legacy.Get()
                                                                           : nullptr;
                    for (auto const& mapping : key.script_fallbacks) {
                        if (mapping.first_codepoint <= mapping.last_codepoint && !mapping.families.empty()) {
                            DWRITE_UNICODE_RANGE const  range{mapping.first_codepoint, mapping.last_codepoint};
                            std::vector<wchar_t const*> ptrs;
                            ptrs.reserve(mapping.families.size());
                            for (auto const& fam : mapping.families) {
                                ptrs.push_back(fam.c_str());
                            }
                            check(builder->AddMapping(&range, 1U, ptrs.data(), static_cast<UINT32>(ptrs.size()), col,
                                                      key.locale.empty() ? nullptr : key.locale.c_str(), nullptr, 1.F),
                                  "Add UI script font fallback mapping");
                        }
                    }
                    ComPtr<IDWriteFontFallback> system_fallback;
                    if (SUCCEEDED(factory2->GetSystemFontFallback(system_fallback.GetAddressOf())) && system_fallback) {
                        check(builder->AddMappings(system_fallback.Get()), "Append system UI font fallback mappings");
                    }
                    ComPtr<IDWriteFontFallback> custom_fallback;
                    check(builder->CreateFontFallback(custom_fallback.GetAddressOf()), "Create UI font fallback");
                    check(format1->SetFontFallback(custom_fallback.Get()), "Assign UI font fallback");
                }
            }
        }

        check(created->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP), "Set UI text wrapping");
        check(created->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER), "Set UI paragraph alignment");
        if (key.center_symbol) {
            check(created->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER), "Center UI symbols");
        }

        while (format_lru.size() >= max_cached_formats) {
            formats.erase(format_lru.back().key);
            format_lru.pop_back();
            ++stats.format_evictions;
        }
        format_lru.push_front({.key = key, .format = created});
        formats.emplace(format_lru.front().key, format_lru.begin());
        ++stats.format_misses;
        stats.retained_formats = format_lru.size();
        return created;
    }
};

ThreadLayoutCache& cache() {
    thread_local ThreadLayoutCache instance;
    return instance;
}

std::vector<DWRITE_CLUSTER_METRICS> clusters(IDWriteTextLayout& layout, std::size_t const maximum) {
    if (!maximum) {
        return {};
    }
    std::vector<DWRITE_CLUSTER_METRICS> values(maximum);
    UINT32                              count = 0U;
    check(layout.GetClusterMetrics(values.data(), static_cast<UINT32>(values.size()), &count), "Read text clusters");
    values.resize(count);
    return values;
}

DWRITE_TEXT_ALIGNMENT to_dwrite_align(TextAlign align) noexcept {
    switch (align) {
        case TextAlign::Leading:
            return DWRITE_TEXT_ALIGNMENT_LEADING;
        case TextAlign::Center:
            return DWRITE_TEXT_ALIGNMENT_CENTER;
        case TextAlign::Trailing:
            return DWRITE_TEXT_ALIGNMENT_TRAILING;
    }
    return DWRITE_TEXT_ALIGNMENT_LEADING;
}

DWRITE_PARAGRAPH_ALIGNMENT to_dwrite_paragraph_align(ParagraphAlign align) noexcept {
    switch (align) {
        case ParagraphAlign::Near:
            return DWRITE_PARAGRAPH_ALIGNMENT_NEAR;
        case ParagraphAlign::Center:
            return DWRITE_PARAGRAPH_ALIGNMENT_CENTER;
        case ParagraphAlign::Far:
            return DWRITE_PARAGRAPH_ALIGNMENT_FAR;
    }
    return DWRITE_PARAGRAPH_ALIGNMENT_CENTER;
}

bool first_strong_rtl(std::wstring_view text) noexcept {
    for (wchar_t const character : text) {
        WORD direction = 0;
        if (!GetStringTypeW(CT_CTYPE2, &character, 1, &direction)) {
            continue;
        }
        if (direction == C2_LEFTTORIGHT) {
            return false;
        }
        if (direction == C2_RIGHTTOLEFT) {
            return true;
        }
    }
    return false;
}

struct RunCollectorSink final : IDWriteTextRenderer {
    struct SourceSpan {
        std::size_t begin = 0;
        std::size_t end = 0;
        bool        rtl = false;
    };

    std::wstring_view          primary_family{};
    std::vector<ShapedRunInfo> runs{};
    std::vector<SourceSpan>    visible_spans{};
    bool                       inspect_details = false;
    std::exception_ptr         error{};

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) noexcept override {
        if (!result) {
            return E_POINTER;
        }
        *result = nullptr;
        if (iid != __uuidof(IUnknown) && iid != __uuidof(IDWriteTextRenderer) && iid != __uuidof(IDWritePixelSnapping)) {
            return E_NOINTERFACE;
        }
        *result = static_cast<IDWriteTextRenderer*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() noexcept override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() noexcept override { return --refs_; }
    HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, BOOL* disabled) noexcept override {
        *disabled = TRUE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* transform) noexcept override {
        *transform = {.m11 = 1.F, .m12 = 0.F, .m21 = 0.F, .m22 = 1.F, .dx = 0.F, .dy = 0.F};
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* pixels) noexcept override {
        *pixels = 1.F;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DrawGlyphRun(void*, FLOAT, FLOAT, DWRITE_MEASURING_MODE, DWRITE_GLYPH_RUN const* run,
                                           DWRITE_GLYPH_RUN_DESCRIPTION const* desc, IUnknown*) noexcept override {
        try {
            if (desc && desc->stringLength > 0U) {
                visible_spans.push_back({.begin = desc->textPosition,
                                         .end = static_cast<std::size_t>(desc->textPosition) + desc->stringLength,
                                         .rtl = run && (run->bidiLevel & 1U) != 0U});
            }
            if (inspect_details && run && run->fontFace) {
                ShapedRunInfo info;
                info.text_position = desc ? desc->textPosition : 0ULL;
                info.text_length = desc ? desc->stringLength : 0ULL;
                info.glyph_count = run->glyphCount;
                for (UINT32 i = 0U; i < run->glyphCount; ++i) {
                    if (run->glyphIndices && run->glyphIndices[i] == 0U) {
                        ++info.missing_glyphs;
                    }
                    if (run->glyphAdvances) {
                        info.advance_width += run->glyphAdvances[i];
                    }
                }
                auto const sims = run->fontFace->GetSimulations();
                info.simulated_bold = (sims & DWRITE_FONT_SIMULATIONS_BOLD) != 0;
                info.simulated_oblique = (sims & DWRITE_FONT_SIMULATIONS_OBLIQUE) != 0;

                DWRITE_FONT_METRICS metrics{};
                run->fontFace->GetMetrics(&metrics);
                if (metrics.designUnitsPerEm > 0U) {
                    float const scale = run->fontEmSize / static_cast<float>(metrics.designUnitsPerEm);
                    info.cap_height_dip = static_cast<float>(metrics.capHeight) * scale;
                    info.x_height_dip = static_cast<float>(metrics.xHeight) * scale;
                    info.ascent_dip = static_cast<float>(metrics.ascent) * scale;
                    info.descent_dip = static_cast<float>(metrics.descent) * scale;
                }

                ComPtr<IDWriteFontFace3> face3;
                if (SUCCEEDED(run->fontFace->QueryInterface(IID_PPV_ARGS(face3.GetAddressOf()))) && face3) {
                    ComPtr<IDWriteLocalizedStrings> fam_names;
                    if (SUCCEEDED(face3->GetFamilyNames(fam_names.GetAddressOf())) && fam_names) {
                        info.family_name = localized_name(fam_names.Get());
                    }
                    ComPtr<IDWriteLocalizedStrings> face_names;
                    if (SUCCEEDED(face3->GetFaceNames(face_names.GetAddressOf())) && face_names) {
                        info.face_name = localized_name(face_names.Get());
                    }
                }
                if (!primary_family.empty() && !info.family_name.empty() && !equals_ignore_case(info.family_name, primary_family)) {
                    info.fallback_family = true;
                }

                ComPtr<IDWriteFontFace5> face5;
                if (SUCCEEDED(run->fontFace->QueryInterface(IID_PPV_ARGS(face5.GetAddressOf()))) && face5) {
                    UINT32 const axis_count = face5->GetFontAxisValueCount();
                    if (axis_count > 0U) {
                        std::vector<DWRITE_FONT_AXIS_VALUE> values(axis_count);
                        if (SUCCEEDED(face5->GetFontAxisValues(values.data(), axis_count))) {
                            info.actual_axes.reserve(axis_count);
                            for (auto const& v : values) {
                                info.actual_axes.push_back({.tag = static_cast<std::uint32_t>(v.axisTag), .value = v.value});
                            }
                        }
                    }
                }
                runs.push_back(std::move(info));
            }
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
    HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, BOOL, BOOL, IUnknown*) noexcept override {
        // Deliberately do not recurse into trimming signs so ellipsis glyphs are never reported as source text runs.
        return S_OK;
    }

private:
    ULONG refs_ = 1UL;
};
} // namespace

IDWriteFactory& text_factory() { return shared_dwrite_factory(); }

TextLayoutStats text_layout_stats() {
    auto& data = cache();
    data.stats.retained_layouts = data.layout_lru.size();
    data.stats.retained_formats = data.format_lru.size();
    data.stats.retained_string_bytes = data.retained_bytes;
    return data.stats;
}

std::size_t clamp_utf16_boundary(std::wstring_view text, std::size_t offset) noexcept {
    offset = std::min(offset, text.size());
    if (offset > 0ULL && offset < text.size()) {
        wchar_t const lead = text[offset - 1ULL];
        wchar_t const trail = text[offset];
        if (lead >= 0xD800 && lead <= 0xDBFF && trail >= 0xDC00 && trail <= 0xDFFF) {
            return offset - 1ULL;
        }
    }
    return offset;
}

ComPtr<IDWriteTextLayout> text_layout(std::wstring_view const text, Size size, StyleRef const& style, TextOverflow overflow) {
    return text_layout(text, size, TextRequest{.style = style, .overflow = overflow});
}

ComPtr<IDWriteTextLayout> text_layout(std::wstring_view const text, Size size, TextRequest const& request) {
    if (!request.style) {
        throw std::invalid_argument("UI text layout requires a resolved text style.");
    }
    float const font_size = request.style->effective_em_dip;
    if (!std::isfinite(font_size) || font_size <= 0.0F) {
        throw std::invalid_argument("UI font size must be positive and finite.");
    }
    if (!std::isfinite(size.width) || !std::isfinite(size.height) || size.width > max_layout_dimension ||
        size.height > max_layout_dimension) {
        throw std::invalid_argument("UI layout dimensions must be finite.");
    }
    if (text.size() > std::numeric_limits<UINT32>::max()) {
        throw std::length_error("UI text is too long for DirectWrite.");
    }

    auto&     data = cache();
    LayoutKey key{.format = FormatKey::from_style(*request.style),
                  .text = std::wstring(text),
                  .width = std::max(1.F, size.width),
                  .height = std::max(1.F, size.height),
                  .overflow = request.overflow,
                  .direction = request.direction,
                  .text_align = request.text_align,
                  .paragraph_align = request.paragraph_align};

    if (auto const found = data.layouts.find(key); found != data.layouts.end()) {
        data.layout_lru.splice(data.layout_lru.begin(), data.layout_lru, found->second);
        ++data.stats.hits;
        return found->second->layout;
    }

    auto const begin = std::chrono::steady_clock::now();
    auto const format = data.acquire_format(key.format);

    ComPtr<IDWriteTextLayout> layout;
    check(shared_dwrite_factory().CreateTextLayout(text.data() ? text.data() : L"", static_cast<UINT32>(text.size()), format.Get(),
                                                   key.width, key.height, layout.GetAddressOf()),
          "Shape UI text");

    if (request.overflow == TextOverflow::Wrap) {
        check(layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP), "Wrap UI text");
        check(layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR), "Align wrapped UI text");
    } else if (request.overflow == TextOverflow::Ellipsis) {
        DWRITE_TRIMMING const       trimming{.granularity = DWRITE_TRIMMING_GRANULARITY_CHARACTER, .delimiter = 0U, .delimiterCount = 0U};
        ComPtr<IDWriteInlineObject> sign;
        check(shared_dwrite_factory().CreateEllipsisTrimmingSign(format.Get(), sign.GetAddressOf()), "Create UI ellipsis");
        check(layout->SetTrimming(&trimming, sign.Get()), "Trim UI text");
    }

    bool const rtl =
        request.direction == ParagraphDirection::RightToLeft || (request.direction == ParagraphDirection::Auto && first_strong_rtl(text));
    if (rtl) {
        check(layout->SetReadingDirection(DWRITE_READING_DIRECTION_RIGHT_TO_LEFT), "Set right-to-left UI reading direction");
        // Edit lines use a wide shaping box and scroll it explicitly. Keep
        // right-to-left paragraphs on the same physical text origin.
        check(layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING), "Align right-to-left UI text");
    } else if (request.direction == ParagraphDirection::LeftToRight) {
        check(layout->SetReadingDirection(DWRITE_READING_DIRECTION_LEFT_TO_RIGHT), "Set left-to-right UI reading direction");
    }

    if (request.text_align) {
        check(layout->SetTextAlignment(to_dwrite_align(*request.text_align)), "Set UI text alignment");
    }
    if (request.paragraph_align) {
        check(layout->SetParagraphAlignment(to_dwrite_paragraph_align(*request.paragraph_align)), "Set UI paragraph alignment");
    }

    DWRITE_TEXT_METRICS shaped{};
    check(layout->GetMetrics(&shaped), "Measure shaped UI text");

    std::size_t const str_bytes = key.text.size() * sizeof(wchar_t);
    while (!data.layout_lru.empty() &&
           (data.layout_lru.size() >= max_cached_layouts || data.retained_bytes + str_bytes > max_cached_string_bytes)) {
        data.retained_bytes -= data.layout_lru.back().string_bytes;
        data.layouts.erase(data.layout_lru.back().key);
        data.layout_lru.pop_back();
        ++data.stats.evictions;
    }

    data.layout_lru.push_front({.key = std::move(key), .layout = layout, .string_bytes = str_bytes});
    data.layouts.emplace(data.layout_lru.front().key, data.layout_lru.begin());
    data.retained_bytes += str_bytes;
    ++data.stats.misses;
    data.stats.retained_layouts = data.layout_lru.size();
    data.stats.retained_string_bytes = data.retained_bytes;
    data.stats.creation_ms += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
    return layout;
}

TextMetrics measure_text_metrics(std::wstring_view text, float width, TextRequest const& request, float max_height) {
    auto const          layout = text_layout(text, {.width = width, .height = max_height}, request);
    DWRITE_TEXT_METRICS metrics{};
    check(layout->GetMetrics(&metrics), "Measure UI text");
    DWRITE_OVERHANG_METRICS overhangs{};
    check(layout->GetOverhangMetrics(&overhangs), "Measure UI text ink overhangs");

    UINT32 line_count = 0U;
    auto   line_hr = layout->GetLineMetrics(nullptr, 0U, &line_count);
    if (line_hr != E_NOT_SUFFICIENT_BUFFER && FAILED(line_hr)) {
        check(line_hr, "Count UI text lines");
    }
    std::vector<DWRITE_LINE_METRICS> lines(line_count);
    if (line_count > 0U) {
        check(layout->GetLineMetrics(lines.data(), line_count, &line_count), "Read UI text line metrics");
    }

    bool  trimmed = false;
    float baseline = 0.F;
    float ascent = 0.F;
    float descent = 0.F;
    for (std::size_t i = 0; i < lines.size(); ++i) {
        if (i == 0ULL) {
            baseline = lines[i].baseline;
            ascent = lines[i].baseline;
            descent = std::max(0.F, lines[i].height - lines[i].baseline);
        }
        trimmed = trimmed || lines[i].isTrimmed != FALSE;
    }

    std::size_t visible_len = text.size();
    if (trimmed) {
        RunCollectorSink collector;
        HRESULT const    draw_hr = layout->Draw(nullptr, &collector, 0.F, 0.F);
        if (collector.error) {
            std::rethrow_exception(collector.error);
        }
        check(draw_hr, "Inspect trimmed UI text runs");
        visible_len = 0ULL;
        for (auto const& span : collector.visible_spans) {
            visible_len = std::max(visible_len, span.end);
        }
    }

    float const layout_w = std::max(1.F, width);
    float const layout_h = std::max(1.F, max_height);
    float const ink_left = -overhangs.left;
    float const ink_top = -overhangs.top;
    float const ink_right = layout_w + overhangs.right;
    float const ink_bottom = layout_h + overhangs.bottom;

    return {.width = metrics.width,
            .width_including_trailing_whitespace = metrics.widthIncludingTrailingWhitespace,
            .height = metrics.height,
            .baseline = baseline,
            .ascent = ascent,
            .descent = descent,
            .ink_bounds = {.x = ink_left,
                           .y = ink_top,
                           .width = std::max(0.F, ink_right - ink_left),
                           .height = std::max(0.F, ink_bottom - ink_top)},
            .line_count = metrics.lineCount,
            .trimmed = trimmed,
            .visible_length = std::min(text.size(), visible_len)};
}

Size measure_text(std::wstring_view text, float width, StyleRef const& style, TextOverflow overflow) {
    auto const          layout = text_layout(text, {.width = width, .height = 65536.0F}, TextRequest{.style = style, .overflow = overflow});
    DWRITE_TEXT_METRICS metrics{};
    check(layout->GetMetrics(&metrics), "Measure UI text");
    return {.width = metrics.width, .height = metrics.height};
}

float role_line_height(StyleRef const& style) {
    auto const m = measure_text_metrics(L"Ag", 4096.F, TextRequest{.style = style, .overflow = TextOverflow::Clip}, 4096.F);
    return std::max(m.height, m.ascent + m.descent);
}

std::vector<ShapedRunInfo> inspect_text_runs(std::wstring_view text, Size box, TextRequest const& request) {
    auto const       layout = text_layout(text, box, request);
    RunCollectorSink collector;
    collector.primary_family = request.style ? std::wstring_view(request.style->effective_family) : std::wstring_view{};
    collector.inspect_details = true;
    HRESULT const hr = layout->Draw(nullptr, &collector, 0.F, 0.F);
    if (collector.error) {
        std::rethrow_exception(collector.error);
    }
    check(hr, "Inspect shaped UI glyph runs");
    return std::move(collector.runs);
}

std::shared_ptr<TextGeometrySnapshot const> make_text_geometry_snapshot(std::wstring_view logical_text, std::wstring_view display_text,
                                                                        std::size_t replace_first, std::size_t replace_last,
                                                                        std::size_t preedit_length, Rect interior, Rect visible_clip,
                                                                        float scroll, StyleRef const& style, bool active_edit) {
    auto snap = std::make_shared<TextGeometrySnapshot>();
    snap->style = style;
    snap->interior = interior;
    snap->clipped = intersect(interior, visible_clip);
    snap->scroll = scroll;
    snap->logical_length = logical_text.size();
    snap->display_length = display_text.size();
    snap->replace_first = std::min(replace_first, logical_text.size());
    snap->replace_last = std::clamp(replace_last, snap->replace_first, logical_text.size());
    snap->preedit_length = preedit_length;
    snap->ellipsized = !active_edit;

    // Logical cluster & word boundaries for ITextRangeProvider navigation.
    snap->cluster_boundaries.push_back(0ULL);
    snap->word_boundaries.push_back(0ULL);
    if (!logical_text.empty() && style) {
        TextLine const logical_line(logical_text, std::max(1.F, interior.height), style);
        for (std::size_t index = 0ULL; index < logical_text.size();) {
            auto const next = std::max(index + 1ULL, logical_line.next(index));
            snap->cluster_boundaries.push_back(next);
            bool const word_start =
                next < logical_text.size() && std::iswspace(logical_text[index]) != 0 && std::iswspace(logical_text[next]) == 0;
            if (word_start) {
                snap->word_boundaries.push_back(next);
            }
            index = next;
        }
    }
    if (snap->cluster_boundaries.back() != logical_text.size()) {
        snap->cluster_boundaries.push_back(logical_text.size());
    }
    if (snap->word_boundaries.back() != logical_text.size()) {
        snap->word_boundaries.push_back(logical_text.size());
    }

    // Placeholder text on empty logical values has zero value characters.
    if ((logical_text.empty() && preedit_length == 0ULL) || display_text.empty() || !style || interior.height <= 0.F) {
        return snap;
    }

    Size const box = active_edit ? Size{.width = 65536.F, .height = std::max(1.F, interior.height)}
                                 : Size{.width = std::max(1.F, interior.width), .height = std::max(1.F, interior.height)};
    auto const overflow = active_edit ? TextOverflow::Clip : TextOverflow::Ellipsis;
    auto const layout = text_layout(display_text, box, TextRequest{.style = style, .overflow = overflow});

    DWRITE_TEXT_METRICS text_metrics{};
    check(layout->GetMetrics(&text_metrics), "Measure snapshot UI text");
    snap->layout_width = text_metrics.widthIncludingTrailingWhitespace;

    // Determine visible source character mask when inactive & ellipsized.
    std::vector<bool> source_visible(display_text.size(), active_edit);
    if (!active_edit) {
        RunCollectorSink collector;
        HRESULT const    hr = layout->Draw(nullptr, &collector, 0.F, 0.F);
        if (collector.error) {
            std::rethrow_exception(collector.error);
        }
        check(hr, "Collect visible ellipsized UI runs");
        for (auto const& span : collector.visible_spans) {
            auto const end = std::min(span.end, source_visible.size());
            for (std::size_t pos = span.begin; pos < end; ++pos) {
                source_visible[pos] = true;
            }
        }
    }

    // Extract per-codepoint/cluster visual boxes in local interior DIPs.
    for (std::size_t disp_pos = 0ULL; disp_pos < display_text.size();) {
        bool const  pair = disp_pos + 1ULL < display_text.size() && display_text[disp_pos] >= 0xD800 && display_text[disp_pos] <= 0xDBFF &&
                           display_text[disp_pos + 1ULL] >= 0xDC00 && display_text[disp_pos + 1ULL] <= 0xDFFF;
        std::size_t next_pos = disp_pos + (pair ? 2ULL : 1ULL);
        // Keep trailing combining marks attached to their base cluster.
        while (next_pos < display_text.size()) {
            wchar_t const ch = display_text[next_pos];
            if ((ch >= 0x0300 && ch <= 0x036F) || (ch >= 0x0591 && ch <= 0x05C7) || (ch >= 0x064B && ch <= 0x065F) ||
                (ch >= 0x20D0 && ch <= 0x20FF) || (ch >= 0xFE20 && ch <= 0xFE2F)) {
                ++next_pos;
            } else {
                break;
            }
        }
        bool any_visible = false;
        for (std::size_t k = disp_pos; k < next_pos; ++k) {
            if (source_visible[k]) {
                any_visible = true;
                break;
            }
        }
        if (any_visible && next_pos > disp_pos) {
            UINT32 count = 0U;
            auto   hr = layout->HitTestTextRange(static_cast<UINT32>(disp_pos), static_cast<UINT32>(next_pos - disp_pos), 0.F, 0.F, nullptr,
                                                 0U, &count);
            if (hr == E_NOT_SUFFICIENT_BUFFER && count > 0U) {
                std::vector<DWRITE_HIT_TEST_METRICS> boxes(count);
                check(layout->HitTestTextRange(static_cast<UINT32>(disp_pos), static_cast<UINT32>(next_pos - disp_pos), 0.F, 0.F,
                                               boxes.data(), count, &count),
                      "Read snapshot cluster boxes");
                bool const in_preedit =
                    preedit_length > 0ULL && disp_pos >= snap->replace_first && next_pos <= snap->replace_first + preedit_length;
                std::size_t const log_first = in_preedit ? snap->replace_first : snap->display_to_logical(disp_pos);
                std::size_t const log_last = in_preedit ? snap->replace_last : std::max(log_first, snap->display_to_logical(next_pos));
                for (UINT32 b = 0U; b < count; ++b) {
                    auto const& m = boxes[b];
                    snap->fragments.push_back({.logical_first = log_first,
                                               .logical_last = log_last,
                                               .display_first = disp_pos,
                                               .display_last = next_pos,
                                               .local = {.x = m.left, .y = m.top, .width = m.width, .height = m.height},
                                               .rtl = (m.bidiLevel & 1U) != 0U});
                }
            }
        }
        disp_pos = next_pos;
    }
    return snap;
}

TextLine::TextLine(std::wstring_view const text, float const height, StyleRef const& style)
    : layout(text_layout(text, {.width = 65536.0F, .height = height}, style)), source(text), length(text.size()) {}

Rect TextLine::caret(std::size_t position) const {
    position = clamp_utf16_boundary(source, position);
    DWRITE_HIT_TEST_METRICS metrics{};
    FLOAT                   x = 0.0F, y = 0.0F;
    bool const              at_end = position >= length && length != 0ULL;
    auto const              index = static_cast<UINT32>(at_end ? length - 1ULL : std::min(length, position));
    check(layout->HitTestTextPosition(index, at_end, &x, &y, &metrics), "Locate text caret");
    return {.x = x, .y = y, .width = 1.0F, .height = metrics.height};
}

std::size_t TextLine::hit(float const x, float const y) const {
    BOOL                    trailing = FALSE, inside = FALSE;
    DWRITE_HIT_TEST_METRICS metrics{};
    check(layout->HitTestPoint(x, y, &trailing, &inside, &metrics), "Hit-test text");
    auto const raw = std::min(length, static_cast<std::size_t>(metrics.textPosition) + (trailing ? metrics.length : 0U));
    return clamp_utf16_boundary(source, raw);
}

std::size_t TextLine::previous(std::size_t position) const {
    position = clamp_utf16_boundary(source, position);
    std::size_t start = 0ULL;
    for (auto const& cluster : clusters(*layout.Get(), length)) {
        if (start + cluster.length >= position) {
            return clamp_utf16_boundary(source, start);
        }
        start += cluster.length;
    }
    return clamp_utf16_boundary(source, start);
}

std::size_t TextLine::next(std::size_t position) const {
    position = clamp_utf16_boundary(source, position);
    std::size_t end = 0ULL;
    for (auto const& cluster : clusters(*layout.Get(), length)) {
        end += cluster.length;
        if (end > position) {
            return clamp_utf16_boundary(source, end);
        }
    }
    return length;
}

std::vector<Rect> TextLine::selection(std::size_t first, std::size_t last) const {
    first = clamp_utf16_boundary(source, first);
    last = clamp_utf16_boundary(source, last);
    if (last <= first) {
        return {};
    }
    std::vector<DWRITE_HIT_TEST_METRICS> metrics;
    UINT32                               count = 0U;
    auto const                           start = static_cast<UINT32>(first);
    auto const                           extent = static_cast<UINT32>(last - first);
    auto const                           size_result = layout->HitTestTextRange(start, extent, 0.0F, 0.0F, nullptr, 0U, &count);
    if (size_result != E_NOT_SUFFICIENT_BUFFER) {
        check(size_result, "Measure text-selection rectangles");
    }
    if (!count) {
        return {};
    }
    metrics.resize(count);
    check(layout->HitTestTextRange(start, extent, 0.0F, 0.0F, metrics.data(), count, &count), "Locate text-selection rectangles");
    std::vector<Rect> result;
    result.reserve(metrics.size());
    for (auto const& metric : metrics) {
        result.push_back({.x = metric.left, .y = metric.top, .width = metric.width, .height = metric.height});
    }
    return result;
}

float TextLine::width() const {
    DWRITE_TEXT_METRICS metrics{};
    check(layout->GetMetrics(&metrics), "Measure UI text");
    return metrics.widthIncludingTrailingWhitespace;
}
} // namespace tajs::ui
