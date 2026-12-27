#include "engine/ui/typography.h"
#include "engine/ui/dwrite_catalog.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cwctype>
#include <format>
#include <mutex>
#include <ranges>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace tajs::ui {
namespace {
using Microsoft::WRL::ComPtr;

constexpr float max_em_dip = 16384.F;

void check_dwrite(HRESULT result, std::string_view operation) {
    if (FAILED(result)) {
        throw std::runtime_error(std::format("{} failed (HRESULT 0x{:08X}).", operation, static_cast<unsigned>(result)));
    }
}

std::wstring lower_wide(std::wstring_view value) {
    std::wstring lowered(value);
    std::ranges::transform(lowered, lowered.begin(), [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    return lowered;
}

bool equals_ignore_case(std::wstring_view a, std::wstring_view b) {
    return a.size() == b.size() &&
           std::ranges::equal(a, b, [](wchar_t lhs, wchar_t rhs) { return std::towlower(lhs) == std::towlower(rhs); });
}

std::wstring read_localized_string(IDWriteLocalizedStrings* strings, wchar_t const* preferred_locale) {
    if (!strings || strings->GetCount() == 0U) {
        return {};
    }
    UINT32 index = 0U;
    BOOL   exists = FALSE;
    if (preferred_locale && *preferred_locale) {
        if (FAILED(strings->FindLocaleName(preferred_locale, &index, &exists)) || !exists) {
            index = 0U;
        }
    }
    if (!exists) {
        wchar_t user_locale[LOCALE_NAME_MAX_LENGTH]{};
        if (GetUserDefaultLocaleName(user_locale, LOCALE_NAME_MAX_LENGTH) > 0 &&
            SUCCEEDED(strings->FindLocaleName(user_locale, &index, &exists)) && exists) {
            // Matched user locale.
        } else if (SUCCEEDED(strings->FindLocaleName(L"en-us", &index, &exists)) && exists) {
            // Matched en-us.
        } else {
            index = 0U;
        }
    }
    UINT32 length = 0U;
    if (FAILED(strings->GetStringLength(index, &length))) {
        return {};
    }
    std::wstring buffer(static_cast<std::size_t>(length) + 1ULL, L'\0');
    if (FAILED(strings->GetString(index, buffer.data(), length + 1U))) {
        return {};
    }
    buffer.resize(length);
    return buffer;
}

std::vector<std::wstring> all_localized_strings(IDWriteLocalizedStrings* strings) {
    std::vector<std::wstring> names;
    if (!strings) {
        return names;
    }
    UINT32 const count = strings->GetCount();
    names.reserve(count);
    for (UINT32 i = 0U; i < count; ++i) {
        UINT32 length = 0U;
        if (FAILED(strings->GetStringLength(i, &length))) {
            continue;
        }
        std::wstring value(static_cast<std::size_t>(length) + 1ULL, L'\0');
        if (SUCCEEDED(strings->GetString(i, value.data(), length + 1U))) {
            value.resize(length);
            if (!std::ranges::any_of(names, [&](std::wstring const& existing) { return equals_ignore_case(existing, value); })) {
                names.push_back(std::move(value));
            }
        }
    }
    return names;
}

std::size_t hash_combine(std::size_t seed, std::size_t value) noexcept {
    return seed ^ (value + 0x9e3779b97f4a7c15ULL + (seed << 6U) + (seed >> 2U));
}

std::size_t style_hash(ResolvedTextStyle const& style) noexcept {
    std::size_t h = std::hash<std::uint64_t>{}(style.catalog_generation);
    h = hash_combine(h, static_cast<std::size_t>(style.slot));
    h = hash_combine(h, static_cast<std::size_t>(style.role));
    h = hash_combine(h, std::hash<std::wstring>{}(style.requested_family));
    h = hash_combine(h, std::hash<std::wstring>{}(style.effective_family));
    h = hash_combine(h, static_cast<std::size_t>(style.family_model));
    h = hash_combine(h, std::hash<float>{}(style.effective_em_dip));
    h = hash_combine(h, std::hash<unsigned>{}(style.requested_weight));
    h = hash_combine(h, std::hash<unsigned>{}(style.effective_weight));
    h = hash_combine(h, static_cast<std::size_t>(style.optical_mode));
    if (style.fixed_optical_points) {
        h = hash_combine(h, std::hash<float>{}(*style.fixed_optical_points));
    }
    for (auto const& axis : style.effective_axes) {
        h = hash_combine(h, axis.tag);
        h = hash_combine(h, std::hash<float>{}(axis.value));
    }
    h = hash_combine(h, style.center_symbol ? 1U : 0U);
    h = hash_combine(h, std::hash<std::wstring>{}(style.locale));
    return h;
}

struct LiveCatalogState : DWriteCatalogSnapshot {
    mutable std::mutex                                                            cache_mutex;
    mutable std::unordered_map<std::wstring, std::optional<FontFamilyCapability>> family_cache;
    mutable std::optional<std::vector<FontFamilyCapability>>                      enumerated_families;
    mutable std::unordered_map<std::uint64_t, bool>                               symbol_probe_cache;

    // Styles keep their originating catalog alive. The reverse index must not own them.
    static constexpr std::size_t                                                 min_sweep_interval = 64;
    std::unordered_multimap<std::size_t, std::weak_ptr<ResolvedTextStyle const>> interned_styles;
    std::size_t                                                                  style_insertions_until_sweep = min_sweep_interval;
};

struct GlobalTypographyRuntime {
    std::mutex                        mutex;
    ComPtr<IDWriteFactory>            factory;
    ComPtr<IDWriteFactory6>           factory6;
    std::uint64_t                     next_generation = 1;
    std::shared_ptr<LiveCatalogState> catalog;
    std::atomic<bool>                 has_scale_override{false};
    std::atomic<float>                scale_override{1.F};
    std::atomic<float>                live_system_scale{1.F};
    std::atomic<bool>                 live_system_scale_available{false};

    GlobalTypographyRuntime() {
        check_dwrite(
            DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), reinterpret_cast<IUnknown**>(factory.GetAddressOf())),
            "Initialize DirectWrite");
        static_cast<void>(factory.As(&factory6));
        rebuild_locked(false);
    }

    void rebuild_locked(bool check_updates) {
        auto next = std::make_shared<LiveCatalogState>();
        next->generation = next_generation++;
        next->factory = factory;
        next->factory6 = factory6;
        if (factory6) {
            ComPtr<IDWriteFontCollection2> typo;
            if (SUCCEEDED(factory6->GetSystemFontCollection(FALSE, DWRITE_FONT_FAMILY_MODEL_TYPOGRAPHIC, typo.GetAddressOf()))) {
                next->typographic = std::move(typo);
            }
        }
        ComPtr<IDWriteFontCollection> sys;
        check_dwrite(factory->GetSystemFontCollection(sys.GetAddressOf(), check_updates ? TRUE : FALSE),
                     "Read DirectWrite system font collection");
        if ((!next->typographic || next->typographic->GetFontFamilyCount() == 0U) && sys->GetFontFamilyCount() == 0U) {
            throw std::runtime_error("DirectWrite reported no locally installed usable font families.");
        }
        next->legacy = std::move(sys);

        auto const has_in = [&](wchar_t const* name) {
            UINT32 index = 0U;
            BOOL   exists = FALSE;
            if (next->typographic && SUCCEEDED(next->typographic->FindFamilyName(name, &index, &exists)) && exists) {
                return true;
            }
            return next->legacy && SUCCEEDED(next->legacy->FindFamilyName(name, &index, &exists)) && exists;
        };
        next->has_fluent_icons = has_in(L"Segoe Fluent Icons");
        next->has_mdl2_assets = has_in(L"Segoe MDL2 Assets");
        catalog = std::move(next);
    }
};

GlobalTypographyRuntime& runtime() {
    static GlobalTypographyRuntime instance;
    return instance;
}

FontFaceCapability inspect_dwrite_face(IDWriteFontFace* base_face, unsigned fallback_weight, unsigned fallback_stretch) {
    FontFaceCapability capability{
        .weight = fallback_weight,
        .stretch = fallback_stretch,
        .simulated_bold = base_face && (base_face->GetSimulations() & DWRITE_FONT_SIMULATIONS_BOLD) != 0,
    };
    if (!base_face) {
        return capability;
    }
    ComPtr<IDWriteFontFace5> face5;
    if (SUCCEEDED(base_face->QueryInterface(IID_PPV_ARGS(face5.GetAddressOf()))) && face5) {
        ComPtr<IDWriteFontResource> resource;
        if (SUCCEEDED(face5->GetFontResource(resource.GetAddressOf())) && resource) {
            UINT32 const count = resource->GetFontAxisCount();
            if (count > 0U) {
                std::vector<DWRITE_FONT_AXIS_RANGE> ranges(count);
                std::vector<DWRITE_FONT_AXIS_VALUE> defaults(count);
                if (SUCCEEDED(resource->GetFontAxisRanges(ranges.data(), count)) &&
                    SUCCEEDED(resource->GetDefaultFontAxisValues(defaults.data(), count))) {
                    capability.axes.reserve(count);
                    for (UINT32 i = 0U; i < count; ++i) {
                        auto const tag = static_cast<std::uint32_t>(ranges[i].axisTag);
                        float      def = ranges[i].minValue;
                        for (auto const& d : defaults) {
                            if (static_cast<std::uint32_t>(d.axisTag) == tag) {
                                def = d.value;
                                break;
                            }
                        }
                        capability.axes.push_back({.tag = tag,
                                                   .minimum = ranges[i].minValue,
                                                   .maximum = ranges[i].maxValue,
                                                   .default_value = std::clamp(def, ranges[i].minValue, ranges[i].maxValue)});
                    }
                }
            }
        }
        UINT32 const val_count = face5->GetFontAxisValueCount();
        if (val_count > 0U) {
            std::vector<DWRITE_FONT_AXIS_VALUE> values(val_count);
            if (SUCCEEDED(face5->GetFontAxisValues(values.data(), val_count))) {
                for (auto const& v : values) {
                    if (static_cast<std::uint32_t>(v.axisTag) == axis_tag_wght && std::isfinite(v.value) && v.value > 0.F) {
                        capability.weight = static_cast<unsigned>(std::lround(std::clamp(v.value, 1.F, 1000.F)));
                    }
                }
            }
        }
    }
    return capability;
}

void merge_axis_union(std::vector<AxisRangeInfo>& union_axes, std::span<AxisRangeInfo const> axes) {
    // Only merge genuinely variable axes from a single font resource; never synthesize a variable range
    // by combining distinct static faces (e.g. Regular 400 and Bold 700).
    for (auto const& axis : axes) {
        if (!axis.variable()) {
            continue;
        }
        auto it = std::ranges::find(union_axes, axis.tag, &AxisRangeInfo::tag);
        if (it == union_axes.end()) {
            union_axes.push_back(axis);
        } else {
            it->minimum = std::min(it->minimum, axis.minimum);
            it->maximum = std::max(it->maximum, axis.maximum);
        }
    }
}

std::optional<FontFamilyCapability> query_live_family(LiveCatalogState const& state, std::wstring_view name) {
    if (name.empty()) {
        return std::nullopt;
    }
    auto const key = lower_wide(name);
    {
        std::scoped_lock const lock(state.cache_mutex);
        if (auto const found = state.family_cache.find(key); found != state.family_cache.end()) {
            return found->second;
        }
    }

    std::optional<FontFamilyCapability> result;
    std::wstring const                  query(name);
    UINT32                              family_index = 0U;
    BOOL                                exists = FALSE;

    if (state.typographic && SUCCEEDED(state.typographic->FindFamilyName(query.c_str(), &family_index, &exists)) && exists) {
        ComPtr<IDWriteFontFamily2> family;
        if (SUCCEEDED(state.typographic->GetFontFamily(family_index, family.GetAddressOf())) && family) {
            FontFamilyCapability cap;
            cap.model = FamilyModel::Typographic;
            ComPtr<IDWriteLocalizedStrings> names;
            if (SUCCEEDED(family->GetFamilyNames(names.GetAddressOf())) && names) {
                cap.canonical_name = read_localized_string(names.Get(), L"en-us");
                cap.localized_name = read_localized_string(names.Get(), nullptr);
                cap.aliases = all_localized_strings(names.Get());
            }
            if (cap.canonical_name.empty()) {
                cap.canonical_name = query;
            }
            if (cap.localized_name.empty()) {
                cap.localized_name = cap.canonical_name;
            }
            ComPtr<IDWriteFontSet1> font_set;
            if (SUCCEEDED(family->GetFontSet(font_set.GetAddressOf())) && font_set) {
                UINT32 const count = font_set->GetFontCount();
                bool         inspected_variable_resource = false;
                for (UINT32 i = 0U; i < count; ++i) {
                    UINT32 range_count = 0U;
                    static_cast<void>(font_set->GetFontAxisRanges(i, nullptr, 0U, &range_count));
                    std::vector<DWRITE_FONT_AXIS_RANGE> ranges(range_count);
                    bool                                has_variable_range = false;
                    unsigned                            weight = 400U;
                    unsigned                            stretch = 5U;
                    bool                                is_oblique_or_italic = false;
                    if (range_count > 0U && SUCCEEDED(font_set->GetFontAxisRanges(i, ranges.data(), range_count, &range_count))) {
                        ranges.resize(range_count);
                        for (auto const& r : ranges) {
                            auto const tag = static_cast<std::uint32_t>(r.axisTag);
                            if (r.maxValue > r.minValue) {
                                has_variable_range = true;
                            }
                            if (tag == axis_tag_wght && std::isfinite(r.minValue) && r.minValue > 0.F) {
                                weight = static_cast<unsigned>(std::lround(std::clamp(r.minValue, 1.F, 1000.F)));
                            } else if ((tag == axis_tag_ital && r.minValue > 0.F) || (tag == axis_tag_slnt && r.minValue != 0.F)) {
                                is_oblique_or_italic = true;
                            }
                        }
                    }
                    if (is_oblique_or_italic && !has_variable_range) {
                        continue;
                    }
                    if (has_variable_range && !inspected_variable_resource) {
                        ComPtr<IDWriteFontFace5> face;
                        if (SUCCEEDED(font_set->CreateFontFace(i, face.GetAddressOf())) && face) {
                            auto face_cap = inspect_dwrite_face(face.Get(), weight, stretch);
                            if (face->HasVariations()) {
                                cap.has_variations = true;
                            }
                            merge_axis_union(cap.union_axes, face_cap.axes);
                            cap.faces.push_back(std::move(face_cap));
                            inspected_variable_resource = true;
                            continue;
                        }
                    }
                    FontFaceCapability face_cap{.weight = weight, .stretch = stretch};
                    if (has_variable_range) {
                        for (auto const& r : ranges) {
                            if (r.maxValue > r.minValue) {
                                face_cap.axes.push_back({.tag = static_cast<std::uint32_t>(r.axisTag),
                                                         .minimum = r.minValue,
                                                         .maximum = r.maxValue,
                                                         .default_value = r.minValue});
                            }
                        }
                        merge_axis_union(cap.union_axes, face_cap.axes);
                    }
                    cap.faces.push_back(std::move(face_cap));
                }
            }
            for (auto const& axis : cap.union_axes) {
                if (axis.variable()) {
                    cap.has_variations = true;
                }
            }
            if (!cap.faces.empty()) {
                result = std::move(cap);
            }
        }
    }

    if (!result && state.legacy && SUCCEEDED(state.legacy->FindFamilyName(query.c_str(), &family_index, &exists)) && exists) {
        ComPtr<IDWriteFontFamily> family;
        if (SUCCEEDED(state.legacy->GetFontFamily(family_index, family.GetAddressOf())) && family) {
            FontFamilyCapability cap;
            cap.model = FamilyModel::WeightStretchStyle;
            ComPtr<IDWriteLocalizedStrings> names;
            if (SUCCEEDED(family->GetFamilyNames(names.GetAddressOf())) && names) {
                cap.canonical_name = read_localized_string(names.Get(), L"en-us");
                cap.localized_name = read_localized_string(names.Get(), nullptr);
                cap.aliases = all_localized_strings(names.Get());
            }
            if (cap.canonical_name.empty()) {
                cap.canonical_name = query;
            }
            if (cap.localized_name.empty()) {
                cap.localized_name = cap.canonical_name;
            }
            UINT32 const count = family->GetFontCount();
            for (UINT32 i = 0U; i < count; ++i) {
                ComPtr<IDWriteFont> font;
                if (SUCCEEDED(family->GetFont(i, font.GetAddressOf())) && font && font->GetStyle() == DWRITE_FONT_STYLE_NORMAL) {
                    ComPtr<IDWriteFontFace> face;
                    if (SUCCEEDED(font->CreateFontFace(face.GetAddressOf())) && face) {
                        auto face_cap = inspect_dwrite_face(face.Get(), static_cast<unsigned>(font->GetWeight()),
                                                            static_cast<unsigned>(font->GetStretch()));
                        merge_axis_union(cap.union_axes, face_cap.axes);
                        cap.faces.push_back(std::move(face_cap));
                    }
                }
            }
            if (cap.faces.empty() && count > 0U) {
                ComPtr<IDWriteFont> font;
                if (SUCCEEDED(family->GetFont(0U, font.GetAddressOf())) && font) {
                    ComPtr<IDWriteFontFace> face;
                    if (SUCCEEDED(font->CreateFontFace(face.GetAddressOf())) && face) {
                        auto face_cap = inspect_dwrite_face(face.Get(), static_cast<unsigned>(font->GetWeight()),
                                                            static_cast<unsigned>(font->GetStretch()));
                        merge_axis_union(cap.union_axes, face_cap.axes);
                        cap.faces.push_back(std::move(face_cap));
                    }
                }
            }
            for (auto const& axis : cap.union_axes) {
                if (axis.variable()) {
                    cap.has_variations = true;
                }
            }
            if (!cap.faces.empty()) {
                result = std::move(cap);
            }
        }
    }

    std::scoped_lock const lock(state.cache_mutex);
    state.family_cache.emplace(key, result);
    return result;
}

FontFaceCapability match_live_instance(LiveCatalogState const& state, FontFamilyCapability const& family, unsigned requested_weight,
                                       std::span<AxisValue const> requested_axes, OpticalMode optical, std::optional<float> fixed_points,
                                       float reference_points) {
    if (family.model == FamilyModel::Typographic && state.typographic) {
        std::vector<DWRITE_FONT_AXIS_VALUE> query_axes;
        query_axes.push_back({.axisTag = DWRITE_FONT_AXIS_TAG_WEIGHT, .value = static_cast<float>(requested_weight)});
        query_axes.push_back({.axisTag = DWRITE_FONT_AXIS_TAG_ITALIC, .value = 0.F});
        query_axes.push_back({.axisTag = DWRITE_FONT_AXIS_TAG_SLANT, .value = 0.F});
        if (optical == OpticalMode::Fixed && fixed_points) {
            query_axes.push_back({.axisTag = DWRITE_FONT_AXIS_TAG_OPTICAL_SIZE, .value = *fixed_points});
        } else if (optical == OpticalMode::Auto) {
            query_axes.push_back({.axisTag = DWRITE_FONT_AXIS_TAG_OPTICAL_SIZE, .value = reference_points});
        }
        for (auto const& axis : requested_axes) {
            query_axes.push_back({.axisTag = static_cast<DWRITE_FONT_AXIS_TAG>(axis.tag), .value = axis.value});
        }
        ComPtr<IDWriteFontList2> matches;
        if (SUCCEEDED(state.typographic->GetMatchingFonts(family.canonical_name.c_str(), query_axes.data(),
                                                          static_cast<UINT32>(query_axes.size()), matches.GetAddressOf())) &&
            matches && matches->GetFontCount() > 0U) {
            ComPtr<IDWriteFontSet1> set;
            if (SUCCEEDED(matches->GetFontSet(set.GetAddressOf())) && set && set->GetFontCount() > 0U) {
                ComPtr<IDWriteFontFace5> face;
                if (SUCCEEDED(set->CreateFontFace(0U, face.GetAddressOf())) && face) {
                    return inspect_dwrite_face(face.Get(), requested_weight, 5U);
                }
            }
        }
    }

    if (state.legacy) {
        UINT32 index = 0U;
        BOOL   exists = FALSE;
        if (SUCCEEDED(state.legacy->FindFamilyName(family.canonical_name.c_str(), &index, &exists)) && exists) {
            ComPtr<IDWriteFontFamily> legacy_family;
            if (SUCCEEDED(state.legacy->GetFontFamily(index, legacy_family.GetAddressOf())) && legacy_family) {
                ComPtr<IDWriteFont> matched;
                auto const          weight = static_cast<DWRITE_FONT_WEIGHT>(std::clamp(requested_weight, 1U, 999U));
                if (SUCCEEDED(legacy_family->GetFirstMatchingFont(weight, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                                                  matched.GetAddressOf())) &&
                    matched) {
                    ComPtr<IDWriteFontFace> face;
                    if (SUCCEEDED(matched->CreateFontFace(face.GetAddressOf())) && face) {
                        auto result = inspect_dwrite_face(face.Get(), static_cast<unsigned>(matched->GetWeight()),
                                                          static_cast<unsigned>(matched->GetStretch()));
                        result.simulated_bold = result.simulated_bold || (matched->GetSimulations() & DWRITE_FONT_SIMULATIONS_BOLD) != 0;
                        return result;
                    }
                }
            }
        }
    }

    // Fallback to closest face in capability table.
    FontFaceCapability const* best = nullptr;
    unsigned                  best_distance = ~0U;
    for (auto const& face : family.faces) {
        auto const* wght = [&]() -> AxisRangeInfo const* {
            auto const it = std::ranges::find(face.axes, axis_tag_wght, &AxisRangeInfo::tag);
            return it == face.axes.end() ? nullptr : &*it;
        }();
        unsigned distance = 0U;
        if (wght && wght->variable()) {
            float const clamped = std::clamp(static_cast<float>(requested_weight), wght->minimum, wght->maximum);
            distance = static_cast<unsigned>(std::lround(std::abs(clamped - static_cast<float>(requested_weight))));
        } else {
            distance = face.weight > requested_weight ? face.weight - requested_weight : requested_weight - face.weight;
        }
        if (!best || distance < best_distance) {
            best = &face;
            best_distance = distance;
        }
    }
    return best ? *best : FontFaceCapability{.weight = requested_weight};
}

FontFaceCapability match_synthetic_instance(FontFamilyCapability const& family, unsigned requested_weight) {
    FontFaceCapability const* best = nullptr;
    unsigned                  best_distance = ~0U;
    for (auto const& face : family.faces) {
        auto const it = std::ranges::find(face.axes, axis_tag_wght, &AxisRangeInfo::tag);
        unsigned   distance = 0U;
        if (it != face.axes.end() && it->variable()) {
            float const clamped = std::clamp(static_cast<float>(requested_weight), it->minimum, it->maximum);
            distance = static_cast<unsigned>(std::lround(std::abs(clamped - static_cast<float>(requested_weight))));
        } else {
            distance = face.weight > requested_weight ? face.weight - requested_weight : requested_weight - face.weight;
        }
        if (!best || distance < best_distance || (distance == best_distance && !face.simulated_bold && best->simulated_bold)) {
            best = &face;
            best_distance = distance;
        }
    }
    if (!best) {
        return {.weight = requested_weight};
    }
    auto matched = *best;
    if (auto const it = std::ranges::find(matched.axes, axis_tag_wght, &AxisRangeInfo::tag); it != matched.axes.end() && it->variable()) {
        matched.weight = static_cast<unsigned>(std::lround(std::clamp(static_cast<float>(requested_weight), it->minimum, it->maximum)));
    } else if (requested_weight >= 600U && matched.weight < 550U) {
        matched.simulated_bold = true;
    }
    return matched;
}

void apply_role_override(RoleSpec& spec, RoleOverride const& over) {
    if (over.family) {
        spec.family = *over.family;
    }
    if (over.em_dip) {
        spec.em_dip = *over.em_dip;
    }
    if (over.weight) {
        spec.weight = *over.weight;
    }
    if (over.optical) {
        spec.optical = *over.optical;
    }
    if (over.fixed_points) {
        spec.fixed_points = *over.fixed_points;
    }
    if (over.axes) {
        spec.axes = *over.axes;
    }
    if (over.center_symbol) {
        spec.center_symbol = *over.center_symbol;
    }
}

void apply_profile_to_role(RoleSpec& spec, TextRole role, TypographyProfile const& profile) {
    if (spec.family != FamilySlot::Symbol) {
        spec.optical = profile.optical;
        if (profile.optical == OpticalMode::Fixed) {
            spec.fixed_points = profile.fixed_optical_points;
        } else {
            spec.fixed_points.reset();
        }
        if (profile.width_axis) {
            auto it = std::ranges::find(spec.axes, axis_tag_wdth, &AxisValue::tag);
            if (it == spec.axes.end()) {
                spec.axes.push_back({.tag = axis_tag_wdth, .value = *profile.width_axis});
            } else {
                it->value = *profile.width_axis;
            }
        }
    }
    if (auto const& over = profile.role_override(role)) {
        apply_role_override(spec, *over);
    }
}

void validate_axes(std::vector<AxisValue> const& axes) {
    for (std::size_t i = 0; i < axes.size(); ++i) {
        auto const& axis = axes[i];
        if (!valid_axis_tag(axis.tag)) {
            throw std::invalid_argument("Invalid OpenType four-byte axis tag.");
        }
        if (!std::isfinite(axis.value)) {
            throw std::invalid_argument("Font variation axis coordinate must be finite.");
        }
        if (axis.tag == axis_tag_wght || axis.tag == axis_tag_opsz) {
            throw std::invalid_argument("Use RoleSpec weight for wght and OpticalMode for opsz.");
        }
        for (std::size_t j = i + 1; j < axes.size(); ++j) {
            if (axes[j].tag == axis.tag) {
                throw std::invalid_argument("Duplicate font variation axis tag in request.");
            }
        }
    }
}

template <class FindFamily, class MatchInstance>
ResolvedTextStyle resolve_common(std::shared_ptr<void const> catalog_owner, std::uint64_t generation, bool axis_api_available,
                                 TextRole role, TypographyProfile const& host, TypographyProfile const* subtree_override,
                                 RoleOverride const* role_override, float sys_scale, FindFamily&& find_family,
                                 MatchInstance&& match_instance) {
    if (!std::isfinite(sys_scale) || sys_scale <= 0.F || sys_scale > 64.F) {
        throw std::invalid_argument("System text scale must be positive and finite.");
    }
    float const host_scale = subtree_override ? subtree_override->text_scale : host.text_scale;
    if (!std::isfinite(host_scale) || host_scale <= 0.F || host_scale > 64.F) {
        throw std::invalid_argument("Host text scale must be positive and finite.");
    }

    RoleSpec spec = default_role_spec(role);
    if (role == TextRole::Code) {
        // Inherit Control defaults/overrides until Code explicitly overrides them.
        RoleSpec control_spec = default_role_spec(TextRole::Control);
        apply_profile_to_role(control_spec, TextRole::Control, host);
        if (subtree_override) {
            apply_profile_to_role(control_spec, TextRole::Control, *subtree_override);
        }
        spec = control_spec;
        spec.family = FamilySlot::Code;
        if (auto const& code_host = host.role_override(TextRole::Code)) {
            apply_role_override(spec, *code_host);
        }
        if (subtree_override) {
            if (auto const& code_sub = subtree_override->role_override(TextRole::Code)) {
                apply_role_override(spec, *code_sub);
            }
        }
    } else {
        apply_profile_to_role(spec, role, host);
        if (subtree_override) {
            apply_profile_to_role(spec, role, *subtree_override);
        }
    }
    if (role_override) {
        apply_role_override(spec, *role_override);
    }

    if (!std::isfinite(spec.em_dip) || spec.em_dip <= 0.F || spec.em_dip > max_em_dip) {
        throw std::invalid_argument("Role font size in DIPs must be positive and finite.");
    }
    if (spec.weight < 1U || spec.weight > 1000U) {
        throw std::invalid_argument("Font weight must be between 1 and 1000.");
    }
    if (spec.optical == OpticalMode::Fixed) {
        if (!spec.fixed_points || !std::isfinite(*spec.fixed_points) || *spec.fixed_points <= 0.F || *spec.fixed_points > 1000.F) {
            throw std::invalid_argument("Fixed optical size requires a finite positive point size.");
        }
    }
    validate_axes(spec.axes);

    bool const  is_symbol = spec.family == FamilySlot::Symbol;
    float const applied_host_scale = is_symbol ? 1.F : host_scale;
    float const applied_sys_scale = is_symbol ? 1.F : sys_scale;
    float const effective_em = spec.em_dip * applied_host_scale * applied_sys_scale;
    if (!std::isfinite(effective_em) || effective_em <= 0.F || effective_em > max_em_dip) {
        throw std::invalid_argument("Effective scaled font size overflowed or is invalid.");
    }

    auto const active_list = [&](std::vector<std::wstring> const& sub, std::vector<std::wstring> const& base) {
        return !sub.empty() ? sub : base;
    };

    std::vector<std::wstring> candidates;
    std::wstring              primary_requested;
    auto const                push_unique = [&](std::wstring_view candidate) {
        if (!candidate.empty() &&
            !std::ranges::any_of(candidates, [&](std::wstring const& existing) { return equals_ignore_case(existing, candidate); })) {
            candidates.emplace_back(candidate);
        }
    };

    auto const& iface_prefs =
        subtree_override ? active_list(subtree_override->interface_families, host.interface_families) : host.interface_families;
    auto const& code_prefs = subtree_override ? active_list(subtree_override->code_families, host.code_families) : host.code_families;
    auto const& sym_prefs = subtree_override ? active_list(subtree_override->symbol_families, host.symbol_families) : host.symbol_families;

    if (spec.family == FamilySlot::Symbol) {
        for (auto const& f : sym_prefs) {
            if (primary_requested.empty() && !f.empty()) {
                primary_requested = f;
            }
            push_unique(f);
        }
        push_unique(L"Segoe Fluent Icons");
        push_unique(L"Segoe MDL2 Assets");
    } else {
        if (spec.family == FamilySlot::Code) {
            for (auto const& f : code_prefs) {
                if (primary_requested.empty() && !f.empty()) {
                    primary_requested = f;
                }
                push_unique(f);
            }
        }
        for (auto const& f : iface_prefs) {
            if (primary_requested.empty() && !f.empty()) {
                primary_requested = f;
            }
            push_unique(f);
        }
        push_unique(L"Segoe UI");
        push_unique(L"Arial");
        push_unique(L"Tahoma");
        push_unique(L"Calibri");
    }

    std::optional<FontFamilyCapability> selected_family;
    for (auto const& candidate : candidates) {
        if (auto found = find_family(candidate)) {
            selected_family = std::move(found);
            break;
        }
    }
    if (!selected_family) {
        // Ask provider for any readable fallback face (`L"*"` sentinel).
        selected_family = find_family(L"*");
    }
    if (!selected_family) {
        throw std::runtime_error("No usable installed font family could be resolved.");
    }

    auto const matches_requested = [&](FontFamilyCapability const& fam, std::wstring_view req) {
        if (req.empty()) {
            return true;
        }
        if (equals_ignore_case(fam.canonical_name, req) || equals_ignore_case(fam.localized_name, req)) {
            return true;
        }
        return std::ranges::any_of(fam.aliases, [&](std::wstring const& alias) { return equals_ignore_case(alias, req); });
    };

    bool const used_fallback = !primary_requested.empty() && !matches_requested(*selected_family, primary_requested);
    auto       requested_sorted = spec.axes;
    std::ranges::sort(requested_sorted, {}, &AxisValue::tag);

    float const reference_pts = effective_em * (72.F / 96.F);

    // Never carry a family-specific variation request into a fallback family.
    std::span<AxisValue const> candidate_axes =
        (!used_fallback && axis_api_available) ? std::span<AxisValue const>(requested_sorted) : std::span<AxisValue const>{};
    auto const matched_face = match_instance(*selected_family, spec.weight, candidate_axes,
                                             axis_api_available ? spec.optical : OpticalMode::Default, spec.fixed_points, reference_pts);

    ResolvedTextStyle out;
    out.catalog_owner = std::move(catalog_owner);
    out.catalog_generation = generation;
    out.slot = spec.family;
    out.role = role;
    out.requested_family = primary_requested;
    out.effective_family = selected_family->canonical_name;
    out.localized_family = selected_family->localized_name;
    out.family_model = axis_api_available ? selected_family->model : FamilyModel::WeightStretchStyle;
    out.role_em_dip = spec.em_dip;
    out.host_text_scale = applied_host_scale;
    out.system_text_scale = applied_sys_scale;
    out.effective_em_dip = effective_em;
    out.reference_optical_points = reference_pts;
    out.requested_weight = spec.weight;
    out.effective_weight = matched_face.weight;
    out.effective_stretch = matched_face.stretch;
    out.requested_axes = requested_sorted;
    out.supported_axes = !matched_face.axes.empty() ? matched_face.axes : selected_family->union_axes;
    out.center_symbol = spec.center_symbol;
    out.used_fallback_family = used_fallback;
    out.simulated_bold = matched_face.simulated_bold;
    out.locale = subtree_override && !subtree_override->locale.empty() ? subtree_override->locale : host.locale;
    out.script_fallbacks =
        subtree_override && !subtree_override->script_fallbacks.empty() ? subtree_override->script_fallbacks : host.script_fallbacks;
    out.variable_capable = axis_api_available && std::ranges::any_of(out.supported_axes, &AxisRangeInfo::variable);

    // Resolve weight axis or static approximation.
    if (auto const* wght = out.find_axis(axis_tag_wght); axis_api_available && wght && wght->variable()) {
        float const req = static_cast<float>(spec.weight);
        float const clamped = std::clamp(req, wght->minimum, wght->maximum);
        out.effective_weight = static_cast<unsigned>(std::lround(clamped));
        if (std::abs(clamped - req) > 0.01F) {
            out.adjustments.push_back({.tag = axis_tag_wght, .requested = req, .effective = clamped, .kind = AxisAdjustmentKind::Clamped});
        }
    } else if (out.effective_weight != out.requested_weight) {
        out.weight_approximated = true;
    }

    // Resolve optical mode against matched resource capabilities.
    if (!axis_api_available || is_symbol) {
        out.optical_mode = OpticalMode::Default;
        if (spec.optical != OpticalMode::Default && !is_symbol) {
            out.adjustments.push_back({.tag = axis_tag_opsz,
                                       .requested = spec.fixed_points.value_or(reference_pts),
                                       .effective = reference_pts,
                                       .kind = AxisAdjustmentKind::InactiveUnsupported});
        }
    } else if (spec.optical == OpticalMode::Auto) {
        out.optical_mode = OpticalMode::Auto;
    } else if (spec.optical == OpticalMode::Fixed && spec.fixed_points) {
        if (auto const* opsz = out.find_axis(axis_tag_opsz); opsz && opsz->variable()) {
            float const clamped = std::clamp(*spec.fixed_points, opsz->minimum, opsz->maximum);
            out.optical_mode = OpticalMode::Fixed;
            out.fixed_optical_points = clamped;
            if (std::abs(clamped - *spec.fixed_points) > 0.001F) {
                out.adjustments.push_back(
                    {.tag = axis_tag_opsz, .requested = *spec.fixed_points, .effective = clamped, .kind = AxisAdjustmentKind::Clamped});
            }
        } else {
            out.optical_mode = OpticalMode::Default;
            out.adjustments.push_back({.tag = axis_tag_opsz,
                                       .requested = *spec.fixed_points,
                                       .effective = opsz ? opsz->default_value : reference_pts,
                                       .kind = AxisAdjustmentKind::InactiveUnsupported});
        }
    }

    // Resolve additional axes (e.g. wdth).
    for (auto const& req_axis : requested_sorted) {
        if (used_fallback || !axis_api_available) {
            out.adjustments.push_back(
                {.tag = req_axis.tag, .requested = req_axis.value, .effective = 0.F, .kind = AxisAdjustmentKind::InactiveUnsupported});
            continue;
        }
        auto const* range = out.find_axis(req_axis.tag);
        if (range && range->variable()) {
            float const clamped = std::clamp(req_axis.value, range->minimum, range->maximum);
            out.effective_axes.push_back({.tag = req_axis.tag, .value = clamped});
            if (std::abs(clamped - req_axis.value) > 0.001F) {
                out.adjustments.push_back(
                    {.tag = req_axis.tag, .requested = req_axis.value, .effective = clamped, .kind = AxisAdjustmentKind::Clamped});
            }
        } else {
            out.adjustments.push_back({.tag = req_axis.tag,
                                       .requested = req_axis.value,
                                       .effective = range ? range->default_value : 0.F,
                                       .kind = AxisAdjustmentKind::InactiveUnsupported});
        }
    }
    std::ranges::sort(out.effective_axes, {}, &AxisValue::tag);

    // Build human-readable diagnostic summary if fallback, simulation, or adjustment occurred.
    if (out.used_fallback_family) {
        out.diagnostic = std::format(L"Requested '{}' unavailable; using '{}'", out.requested_family, out.effective_family);
    }
    if (out.simulated_bold) {
        if (!out.diagnostic.empty()) {
            out.diagnostic += L" · ";
        }
        out.diagnostic += L"Algorithmic bold simulation";
    } else if (out.weight_approximated) {
        if (!out.diagnostic.empty()) {
            out.diagnostic += L" · ";
        }
        out.diagnostic += std::format(L"Nearest static weight {} (requested {})", out.effective_weight, out.requested_weight);
    }
    for (auto const& adj : out.adjustments) {
        if (!out.diagnostic.empty()) {
            out.diagnostic += L" · ";
        }
        auto const tag_name = format_axis_tag_wide(adj.tag);
        if (adj.kind == AxisAdjustmentKind::Clamped) {
            out.diagnostic += std::format(L"{} clamped {:.2f} → {:.2f}", tag_name, adj.requested, adj.effective);
        } else {
            out.diagnostic += std::format(L"{} {:.2f} inactive on '{}'", tag_name, adj.requested, out.effective_family);
        }
    }
    return out;
}
} // namespace

std::string format_axis_tag(std::uint32_t tag) {
    char const chars[4]{static_cast<char>(tag & 0xFFU), static_cast<char>((tag >> 8U) & 0xFFU), static_cast<char>((tag >> 16U) & 0xFFU),
                        static_cast<char>((tag >> 24U) & 0xFFU)};
    return std::string(chars, 4);
}

std::wstring format_axis_tag_wide(std::uint32_t tag) {
    auto const narrow = format_axis_tag(tag);
    return std::wstring(narrow.begin(), narrow.end());
}

RoleSpec default_role_spec(TextRole role) {
    switch (role) {
        case TextRole::Body:
            return {.family = FamilySlot::Interface, .em_dip = 14.F, .weight = 400U};
        case TextRole::Control:
            return {.family = FamilySlot::Interface, .em_dip = 13.F, .weight = 400U};
        case TextRole::ControlStrong:
            return {.family = FamilySlot::Interface, .em_dip = 13.F, .weight = 600U};
        case TextRole::Caption:
            return {.family = FamilySlot::Interface, .em_dip = 12.F, .weight = 400U};
        case TextRole::Heading:
            return {.family = FamilySlot::Interface, .em_dip = 15.F, .weight = 600U};
        case TextRole::Title:
            return {.family = FamilySlot::Interface, .em_dip = 18.F, .weight = 600U};
        case TextRole::Code:
            return {.family = FamilySlot::Code, .em_dip = 13.F, .weight = 400U};
        case TextRole::Icon:
            return {.family = FamilySlot::Symbol, .em_dip = 16.F, .weight = 400U, .center_symbol = true};
    }
    return {};
}

AxisRangeInfo const* ResolvedTextStyle::find_axis(std::uint32_t tag) const noexcept {
    auto const it = std::ranges::find(supported_axes, tag, &AxisRangeInfo::tag);
    return it == supported_axes.end() ? nullptr : &*it;
}

bool ResolvedTextStyle::same_content(ResolvedTextStyle const& other) const noexcept {
    return catalog_generation == other.catalog_generation && slot == other.slot && role == other.role &&
           requested_family == other.requested_family && effective_family == other.effective_family &&
           localized_family == other.localized_family && family_model == other.family_model && role_em_dip == other.role_em_dip &&
           host_text_scale == other.host_text_scale && system_text_scale == other.system_text_scale &&
           effective_em_dip == other.effective_em_dip && requested_weight == other.requested_weight &&
           effective_weight == other.effective_weight && effective_stretch == other.effective_stretch &&
           optical_mode == other.optical_mode && fixed_optical_points == other.fixed_optical_points &&
           requested_axes == other.requested_axes && effective_axes == other.effective_axes && supported_axes == other.supported_axes &&
           adjustments == other.adjustments && script_fallbacks == other.script_fallbacks && locale == other.locale &&
           center_symbol == other.center_symbol && used_fallback_family == other.used_fallback_family &&
           weight_approximated == other.weight_approximated && simulated_bold == other.simulated_bold &&
           variable_capable == other.variable_capable;
}

AxisRangeInfo const* FontFamilyCapability::find_axis(std::uint32_t tag) const noexcept {
    auto const it = std::ranges::find(union_axes, tag, &AxisRangeInfo::tag);
    return it == union_axes.end() ? nullptr : &*it;
}

IDWriteFactory& shared_dwrite_factory() { return *runtime().factory.Get(); }

IDWriteFactory6* shared_dwrite_factory6() { return runtime().factory6.Get(); }

std::shared_ptr<DWriteCatalogSnapshot const> current_dwrite_catalog() {
    auto&                  rt = runtime();
    std::scoped_lock const lock(rt.mutex);
    return rt.catalog;
}

DWriteCatalogSnapshot const* style_dwrite_catalog(ResolvedTextStyle const& style) noexcept {
    return static_cast<DWriteCatalogSnapshot const*>(style.catalog_owner.get());
}

void refresh_font_catalog() {
    auto&                  rt = runtime();
    std::scoped_lock const lock(rt.mutex);
    rt.rebuild_locked(true);
}

std::uint64_t font_catalog_generation() { return current_dwrite_catalog()->generation; }

std::optional<FontFamilyCapability> find_installed_family(std::wstring_view name) {
    if (name.empty() || name == L"*") {
        return std::nullopt;
    }
    auto&                             rt = runtime();
    std::shared_ptr<LiveCatalogState> cat;
    {
        std::scoped_lock const lock(rt.mutex);
        cat = rt.catalog;
    }
    return query_live_family(*cat, name);
}

bool has_installed_family(std::wstring_view name) { return find_installed_family(name).has_value(); }

std::vector<FontFamilyCapability> installed_font_families() {
    auto&                             rt = runtime();
    std::shared_ptr<LiveCatalogState> cat;
    {
        std::scoped_lock const lock(rt.mutex);
        cat = rt.catalog;
    }
    {
        std::scoped_lock const lock(cat->cache_mutex);
        if (cat->enumerated_families) {
            return *cat->enumerated_families;
        }
    }

    std::vector<std::wstring> names;
    if (cat->typographic) {
        UINT32 const count = cat->typographic->GetFontFamilyCount();
        names.reserve(count);
        for (UINT32 i = 0U; i < count; ++i) {
            ComPtr<IDWriteFontFamily2> family;
            if (SUCCEEDED(cat->typographic->GetFontFamily(i, family.GetAddressOf())) && family) {
                ComPtr<IDWriteLocalizedStrings> family_names;
                if (SUCCEEDED(family->GetFamilyNames(family_names.GetAddressOf())) && family_names) {
                    auto canonical = read_localized_string(family_names.Get(), L"en-us");
                    if (!canonical.empty()) {
                        names.push_back(std::move(canonical));
                    }
                }
            }
        }
    } else if (cat->legacy) {
        UINT32 const count = cat->legacy->GetFontFamilyCount();
        names.reserve(count);
        for (UINT32 i = 0U; i < count; ++i) {
            ComPtr<IDWriteFontFamily> family;
            if (SUCCEEDED(cat->legacy->GetFontFamily(i, family.GetAddressOf())) && family) {
                ComPtr<IDWriteLocalizedStrings> family_names;
                if (SUCCEEDED(family->GetFamilyNames(family_names.GetAddressOf())) && family_names) {
                    auto canonical = read_localized_string(family_names.Get(), L"en-us");
                    if (!canonical.empty()) {
                        names.push_back(std::move(canonical));
                    }
                }
            }
        }
    }

    std::vector<FontFamilyCapability> list;
    list.reserve(names.size());
    for (auto const& name : names) {
        if (auto cap = query_live_family(*cat, name)) {
            list.push_back(std::move(*cap));
        }
    }
    std::ranges::sort(list, [](FontFamilyCapability const& a, FontFamilyCapability const& b) {
        return lower_wide(a.localized_name) < lower_wide(b.localized_name);
    });
    list.erase(
        std::ranges::unique(list, [](FontFamilyCapability const& a,
                                     FontFamilyCapability const& b) { return equals_ignore_case(a.canonical_name, b.canonical_name); })
            .begin(),
        list.end());

    std::scoped_lock const lock(cat->cache_mutex);
    cat->enumerated_families = list;
    return list;
}

std::optional<std::wstring> detect_installed_sf_family() {
    static constexpr std::array candidates{L"SF Pro", L"SF Pro Text", L"SF Pro Display", L"SF Compact", L"SF Compact Text"};
    for (auto const* candidate : candidates) {
        if (auto const found = find_installed_family(candidate)) {
            return found->canonical_name;
        }
    }
    return std::nullopt;
}

namespace {
void refresh_winrt_text_scale_once(GlobalTypographyRuntime& rt) noexcept {
    static std::once_flag once;
    std::call_once(once, [&rt] {
        HMODULE const combase = GetModuleHandleW(L"combase.dll") ? GetModuleHandleW(L"combase.dll") : LoadLibraryW(L"combase.dll");
        if (!combase) {
            return;
        }
        using RoInitializeFn = HRESULT(WINAPI*)(int);
        using WindowsCreateStringReferenceFn = HRESULT(WINAPI*)(PCWSTR, UINT32, void*, void**);
        using RoActivateInstanceFn = HRESULT(WINAPI*)(void*, IUnknown**);
        auto const ro_init = reinterpret_cast<RoInitializeFn>(GetProcAddress(combase, "RoInitialize"));
        auto const make_ref = reinterpret_cast<WindowsCreateStringReferenceFn>(GetProcAddress(combase, "WindowsCreateStringReference"));
        auto const activate = reinterpret_cast<RoActivateInstanceFn>(GetProcAddress(combase, "RoActivateInstance"));
        if (!make_ref || !activate) {
            return;
        }
        if (ro_init) {
            HRESULT const hr = ro_init(1);
            if (FAILED(hr) && hr != RPC_E_CHANGED_MODE) {
                return;
            }
        }
        struct alignas(void*) RawHStringHeader {
            std::byte reserved[24]{};
        } header;
        void*             hstr = nullptr;
        constexpr wchar_t name[] = L"Windows.UI.ViewManagement.UISettings";
        if (FAILED(make_ref(name, static_cast<UINT32>(std::size(name) - 1ULL), &header, &hstr))) {
            return;
        }
        ComPtr<IUnknown> unk;
        if (FAILED(activate(hstr, unk.GetAddressOf())) || !unk) {
            return;
        }
        // IUISettings2: {bad82401-2721-44f9-bb91-2bb228be442f}
        static constexpr GUID iid_ui_settings2{0xbad82401, 0x2721, 0x44f9, {0xbb, 0x91, 0x2b, 0xb2, 0x28, 0xbe, 0x44, 0x2f}};
        struct RawUISettings2 : IUnknown {
            virtual HRESULT STDMETHODCALLTYPE GetIids(ULONG*, GUID**) = 0;
            virtual HRESULT STDMETHODCALLTYPE GetRuntimeClassName(void**) = 0;
            virtual HRESULT STDMETHODCALLTYPE GetTrustLevel(int*) = 0;
            virtual HRESULT STDMETHODCALLTYPE get_TextScaleFactor(double* value) = 0;
        };
        ComPtr<RawUISettings2> settings2;
        if (SUCCEEDED(unk->QueryInterface(iid_ui_settings2, reinterpret_cast<void**>(settings2.GetAddressOf()))) && settings2) {
            double factor = 1.0;
            if (SUCCEEDED(settings2->get_TextScaleFactor(&factor)) && std::isfinite(factor) && factor > 0.0) {
                rt.live_system_scale.store(static_cast<float>(factor), std::memory_order_release);
                rt.live_system_scale_available.store(true, std::memory_order_release);
            }
        }
    });
}
} // namespace

float system_text_scale() noexcept {
    auto& rt = runtime();
    if (rt.has_scale_override.load(std::memory_order_acquire)) {
        return rt.scale_override.load(std::memory_order_acquire);
    }
    refresh_winrt_text_scale_once(rt);
    return rt.live_system_scale.load(std::memory_order_acquire);
}

bool system_text_scale_available() noexcept {
    auto& rt = runtime();
    if (rt.has_scale_override.load(std::memory_order_acquire)) {
        return true;
    }
    refresh_winrt_text_scale_once(rt);
    return rt.live_system_scale_available.load(std::memory_order_acquire);
}

void notify_system_text_scale(float scale, bool available) noexcept {
    auto& rt = runtime();
    if (std::isfinite(scale) && scale > 0.F) {
        rt.live_system_scale.store(scale, std::memory_order_release);
    }
    rt.live_system_scale_available.store(available, std::memory_order_release);
}

void set_system_text_scale_override_for_testing(std::optional<float> scale) noexcept {
    auto& rt = runtime();
    if (scale && std::isfinite(*scale) && *scale > 0.F) {
        rt.scale_override.store(*scale, std::memory_order_release);
        rt.has_scale_override.store(true, std::memory_order_release);
    } else {
        rt.has_scale_override.store(false, std::memory_order_release);
    }
}

namespace {
bool collection_has_codepoint(IDWriteFontCollection* collection, wchar_t const* family_name, UINT32 codepoint) {
    if (!collection) {
        return false;
    }
    UINT32 index = 0U;
    BOOL   exists = FALSE;
    if (FAILED(collection->FindFamilyName(family_name, &index, &exists)) || !exists) {
        return false;
    }
    ComPtr<IDWriteFontFamily> family;
    if (FAILED(collection->GetFontFamily(index, family.GetAddressOf())) || !family) {
        return false;
    }
    ComPtr<IDWriteFont> font;
    if (FAILED(family->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_NORMAL, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL,
                                            font.GetAddressOf())) ||
        !font) {
        return false;
    }
    ComPtr<IDWriteFontFace> face;
    if (FAILED(font->CreateFontFace(face.GetAddressOf())) || !face) {
        return false;
    }
    UINT16 glyph = 0U;
    return SUCCEEDED(face->GetGlyphIndices(&codepoint, 1U, &glyph)) && glyph != 0U;
}
} // namespace

SymbolResolution resolve_symbol_glyph(wchar_t codepoint, float token_em_dip, bool center) {
    if (!std::isfinite(token_em_dip) || token_em_dip <= 0.F || token_em_dip > max_em_dip) {
        throw std::invalid_argument("Icon token size must be positive and finite.");
    }
    auto&                             rt = runtime();
    std::shared_ptr<LiveCatalogState> cat;
    {
        std::scoped_lock const lock(rt.mutex);
        cat = rt.catalog;
    }

    auto const probe = [&](wchar_t const* family, std::uint64_t slot_bit) {
        std::uint64_t const key = (static_cast<std::uint64_t>(static_cast<std::uint16_t>(codepoint)) << 1U) | slot_bit;
        {
            std::scoped_lock const lock(cat->cache_mutex);
            if (auto const found = cat->symbol_probe_cache.find(key); found != cat->symbol_probe_cache.end()) {
                return found->second;
            }
        }
        IDWriteFontCollection* col = cat->typographic ? static_cast<IDWriteFontCollection*>(cat->typographic.Get()) : cat->legacy.Get();
        bool const             has = collection_has_codepoint(col, family, static_cast<UINT32>(static_cast<std::uint16_t>(codepoint)));
        std::scoped_lock const lock(cat->cache_mutex);
        cat->symbol_probe_cache.emplace(key, has);
        return has;
    };

    if (codepoint != L'\0') {
        if (cat->has_fluent_icons && probe(L"Segoe Fluent Icons", 0ULL)) {
            TypographyProfile host;
            host.symbol_families = {L"Segoe Fluent Icons"};
            RoleOverride over{.family = FamilySlot::Symbol, .em_dip = token_em_dip, .center_symbol = center};
            return {.style = resolve_text_style(TextRole::Icon, host, nullptr, &over, 1.F),
                    .codepoint = codepoint,
                    .has_glyph = true,
                    .family = L"Segoe Fluent Icons"};
        }
        if (cat->has_mdl2_assets && probe(L"Segoe MDL2 Assets", 1ULL)) {
            TypographyProfile host;
            host.symbol_families = {L"Segoe MDL2 Assets"};
            RoleOverride over{.family = FamilySlot::Symbol, .em_dip = token_em_dip, .center_symbol = center};
            return {.style = resolve_text_style(TextRole::Icon, host, nullptr, &over, 1.F),
                    .codepoint = codepoint,
                    .has_glyph = true,
                    .family = L"Segoe MDL2 Assets"};
        }
    }
    RoleOverride over{.family = FamilySlot::Symbol, .em_dip = token_em_dip, .center_symbol = center};
    return {.style = resolve_text_style(TextRole::Icon, {}, nullptr, &over, 1.F), .codepoint = codepoint, .has_glyph = false};
}

StyleRef resolve_icon_style(float token_em_dip, bool center, TypographyProfile const& host) {
    RoleOverride over{.family = FamilySlot::Symbol, .em_dip = token_em_dip, .center_symbol = center};
    return resolve_text_style(TextRole::Icon, host, nullptr, &over, 1.F);
}

StyleRef resolve_text_style(TextRole role, TypographyProfile const& host, TypographyProfile const* subtree_override,
                            RoleOverride const* role_override, std::optional<float> explicit_system_scale) {
    auto&                             rt = runtime();
    std::shared_ptr<LiveCatalogState> cat;
    {
        std::scoped_lock const lock(rt.mutex);
        cat = rt.catalog;
    }

    float const sys_scale = explicit_system_scale.value_or(system_text_scale());
    auto        resolved = resolve_common(
        cat, cat->generation, cat->factory6 != nullptr && cat->typographic != nullptr, role, host, subtree_override, role_override,
        sys_scale,
        [&cat](std::wstring_view candidate) -> std::optional<FontFamilyCapability> {
            if (candidate == L"*") {
                IDWriteFontCollection* col =
                    cat->typographic ? static_cast<IDWriteFontCollection*>(cat->typographic.Get()) : cat->legacy.Get();
                if (!col) {
                    return std::nullopt;
                }
                UINT32 const count = col->GetFontFamilyCount();
                for (UINT32 i = 0U; i < count; ++i) {
                    ComPtr<IDWriteFontFamily> fam;
                    if (SUCCEEDED(col->GetFontFamily(i, fam.GetAddressOf())) && fam) {
                        ComPtr<IDWriteLocalizedStrings> names;
                        if (SUCCEEDED(fam->GetFamilyNames(names.GetAddressOf())) && names) {
                            auto const name = read_localized_string(names.Get(), L"en-us");
                            if (!name.empty()) {
                                if (auto found = query_live_family(*cat, name)) {
                                    return found;
                                }
                            }
                        }
                    }
                }
                return std::nullopt;
            }
            return query_live_family(*cat, candidate);
        },
        [&cat](FontFamilyCapability const& family, unsigned weight, std::span<AxisValue const> axes, OpticalMode optical,
               std::optional<float> fixed_pts,
               float                ref_pts) { return match_live_instance(*cat, family, weight, axes, optical, fixed_pts, ref_pts); });

    auto const             bucket_key = style_hash(resolved);
    std::scoped_lock const lock(cat->cache_mutex);
    auto&                  styles = cat->interned_styles;
    auto const [first, last] = styles.equal_range(bucket_key);
    for (auto it = first; it != last;) {
        auto existing = it->second.lock();
        if (!existing) {
            it = styles.erase(it);
        } else if (existing->same_content(resolved)) {
            return existing;
        } else {
            ++it;
        }
    }
    auto interned = std::make_shared<ResolvedTextStyle const>(std::move(resolved));
    styles.emplace(bucket_key, interned);
    // One-off sizes may never be looked up again. Amortize full sweeps over the live set.
    if (--cat->style_insertions_until_sweep == 0) {
        std::erase_if(styles, [](auto const& entry) { return entry.second.expired(); });
        cat->style_insertions_until_sweep = std::max(LiveCatalogState::min_sweep_interval, styles.size());
    }
    return interned;
}

StyleRef resolve_text_style_synthetic(SyntheticCatalogSpec const& catalog, TextRole role, TypographyProfile const& host,
                                      TypographyProfile const* subtree_override, RoleOverride const* role_override, float system_scale) {
    auto resolved = resolve_common(
        nullptr, catalog.generation, catalog.axis_api_available, role, host, subtree_override, role_override, system_scale,
        [&catalog](std::wstring_view candidate) -> std::optional<FontFamilyCapability> {
            if (candidate == L"*") {
                return catalog.families.empty() ? std::nullopt : std::optional(catalog.families.front());
            }
            for (auto const& fam : catalog.families) {
                if (!catalog.axis_api_available && fam.model == FamilyModel::Typographic) {
                    // When typographic axis APIs are unavailable, only legacy WWS entries or non-typographic names match.
                    continue;
                }
                if (equals_ignore_case(fam.canonical_name, candidate) || equals_ignore_case(fam.localized_name, candidate) ||
                    std::ranges::any_of(fam.aliases, [&](std::wstring const& a) { return equals_ignore_case(a, candidate); })) {
                    return fam;
                }
            }
            for (auto const& fam : catalog.families) {
                if (equals_ignore_case(fam.canonical_name, candidate) || equals_ignore_case(fam.localized_name, candidate) ||
                    std::ranges::any_of(fam.aliases, [&](std::wstring const& a) { return equals_ignore_case(a, candidate); })) {
                    return fam;
                }
            }
            return std::nullopt;
        },
        [](FontFamilyCapability const& family, unsigned weight, std::span<AxisValue const>, OpticalMode, std::optional<float>, float) {
            return match_synthetic_instance(family, weight);
        });
    return std::make_shared<ResolvedTextStyle const>(std::move(resolved));
}
} // namespace tajs::ui
