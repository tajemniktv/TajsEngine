#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace tajs::ui {
enum class FamilySlot : std::uint8_t { Interface, Code, Symbol };

enum class TextRole : std::uint8_t { Body, Control, ControlStrong, Caption, Heading, Title, Code, Icon };

inline constexpr std::size_t text_role_count = 8;

enum class OpticalMode : std::uint8_t { Default, Auto, Fixed };

enum class Density : std::uint8_t { Compact, Standard, Comfortable };

enum class TextOverflow : std::uint8_t { Clip, Ellipsis, Wrap };

enum class ParagraphDirection : std::uint8_t { Auto, LeftToRight, RightToLeft };

enum class TextAlign : std::uint8_t { Leading, Center, Trailing };

enum class ParagraphAlign : std::uint8_t { Near, Center, Far };

enum class FamilyModel : std::uint8_t { Typographic, WeightStretchStyle };

[[nodiscard]] constexpr std::uint32_t axis_tag(char a, char b, char c, char d) noexcept {
    return static_cast<std::uint32_t>(static_cast<std::uint8_t>(a)) | (static_cast<std::uint32_t>(static_cast<std::uint8_t>(b)) << 8U) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(c)) << 16U) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(d)) << 24U);
}

[[nodiscard]] constexpr bool valid_axis_tag(std::uint32_t tag) noexcept {
    for (unsigned shift = 0U; shift < 32U; shift += 8U) {
        auto const byte = (tag >> shift) & 0xFFU;
        if (byte < 0x20U || byte > 0x7EU) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] std::string format_axis_tag(std::uint32_t tag);
[[nodiscard]] std::wstring format_axis_tag_wide(std::uint32_t tag);

inline constexpr std::uint32_t axis_tag_wght = axis_tag('w', 'g', 'h', 't');
inline constexpr std::uint32_t axis_tag_wdth = axis_tag('w', 'd', 't', 'h');
inline constexpr std::uint32_t axis_tag_opsz = axis_tag('o', 'p', 's', 'z');
inline constexpr std::uint32_t axis_tag_slnt = axis_tag('s', 'l', 'n', 't');
inline constexpr std::uint32_t axis_tag_ital = axis_tag('i', 't', 'a', 'l');

struct AxisValue {
    std::uint32_t tag = 0;
    float         value = 0.F;
    bool operator==(AxisValue const&) const = default;
};

struct AxisRangeInfo {
    std::uint32_t tag = 0;
    float         minimum = 0.F;
    float         maximum = 0.F;
    float         default_value = 0.F;

    [[nodiscard]] constexpr bool variable() const noexcept { return maximum > minimum; }
    bool operator==(AxisRangeInfo const&) const = default;
};

enum class AxisAdjustmentKind : std::uint8_t { Clamped, InactiveUnsupported };

struct AxisAdjustment {
    std::uint32_t      tag = 0;
    float              requested = 0.F;
    float              effective = 0.F;
    AxisAdjustmentKind kind = AxisAdjustmentKind::Clamped;
    bool operator==(AxisAdjustment const&) const = default;
};

struct ScriptFallback {
    std::uint32_t             first_codepoint = 0;
    std::uint32_t             last_codepoint = 0;
    std::vector<std::wstring> families{};
    bool operator==(ScriptFallback const&) const = default;
};

struct RoleSpec {
    FamilySlot             family = FamilySlot::Interface;
    float                  em_dip = 13.F;
    unsigned               weight = 400U;
    OpticalMode            optical = OpticalMode::Default;
    std::optional<float>   fixed_points{};
    std::vector<AxisValue> axes{};
    bool                   center_symbol = false;
    bool operator==(RoleSpec const&) const = default;
};

struct RoleOverride {
    std::optional<FamilySlot>             family{};
    std::optional<float>                  em_dip{};
    std::optional<unsigned>               weight{};
    std::optional<OpticalMode>            optical{};
    std::optional<float>                  fixed_points{};
    std::optional<std::vector<AxisValue>> axes{};
    std::optional<bool>                   center_symbol{};
    bool operator==(RoleOverride const&) const = default;
};

struct DensityMetrics {
    float section_gap = 8.F;
    float field_inset_x = 6.F;
    float min_padding_y = 3.F;
    float control_pitch = 28.F;
    float inspector_pitch = 26.F;
    float folder_pitch = 23.F;
    float input_floor = 0.F;
    bool operator==(DensityMetrics const&) const = default;
};

[[nodiscard]] constexpr DensityMetrics density_metrics(Density density) noexcept {
    switch (density) {
        case Density::Compact:
            return {.section_gap = 6.F,
                    .field_inset_x = 5.F,
                    .min_padding_y = 2.F,
                    .control_pitch = 24.F,
                    .inspector_pitch = 24.F,
                    .folder_pitch = 22.F};
        case Density::Standard:
            return {.section_gap = 8.F,
                    .field_inset_x = 6.F,
                    .min_padding_y = 3.F,
                    .control_pitch = 28.F,
                    .inspector_pitch = 26.F,
                    .folder_pitch = 23.F};
        case Density::Comfortable:
            return {.section_gap = 12.F,
                    .field_inset_x = 8.F,
                    .min_padding_y = 5.F,
                    .control_pitch = 34.F,
                    .inspector_pitch = 32.F,
                    .folder_pitch = 30.F};
    }
    return {};
}

[[nodiscard]] RoleSpec default_role_spec(TextRole role);

struct TypographyProfile {
    std::vector<std::wstring>                                interface_families{};
    std::vector<std::wstring>                                code_families{};
    std::vector<std::wstring>                                symbol_families{};
    std::vector<ScriptFallback>                              script_fallbacks{};
    float                                                    text_scale = 1.F;
    Density                                                  density = Density::Standard;
    OpticalMode                                              optical = OpticalMode::Default;
    std::optional<float>                                     fixed_optical_points{};
    std::optional<float>                                     width_axis{};
    std::array<std::optional<RoleOverride>, text_role_count> role_overrides{};
    std::wstring                                             locale{};
    float                                                    input_target_floor = 0.F;

    [[nodiscard]] std::optional<RoleOverride>& role_override(TextRole role) { return role_overrides[static_cast<std::size_t>(role)]; }
    [[nodiscard]] std::optional<RoleOverride> const& role_override(TextRole role) const {
        return role_overrides[static_cast<std::size_t>(role)];
    }
    bool operator==(TypographyProfile const&) const = default;
};

struct ResolvedTextStyle {
    std::shared_ptr<void const> catalog_owner{};
    std::uint64_t               catalog_generation = 0;
    FamilySlot                  slot = FamilySlot::Interface;
    TextRole                    role = TextRole::Control;
    std::wstring                requested_family{};
    std::wstring                effective_family = L"Segoe UI";
    std::wstring                localized_family = L"Segoe UI";
    FamilyModel                 family_model = FamilyModel::Typographic;
    float                       role_em_dip = 13.F;
    float                       host_text_scale = 1.F;
    float                       system_text_scale = 1.F;
    float                       effective_em_dip = 13.F;
    float                       reference_optical_points = 9.75F;
    unsigned                    requested_weight = 400U;
    unsigned                    effective_weight = 400U;
    unsigned                    effective_stretch = 5U; // DWRITE_FONT_STRETCH_NORMAL
    OpticalMode                 optical_mode = OpticalMode::Default;
    std::optional<float>        fixed_optical_points{};
    std::vector<AxisValue>      requested_axes{};
    std::vector<AxisValue>      effective_axes{};
    std::vector<AxisRangeInfo>  supported_axes{};
    std::vector<AxisAdjustment> adjustments{};
    std::vector<ScriptFallback> script_fallbacks{};
    std::wstring                locale{};
    bool                        center_symbol = false;
    bool                        used_fallback_family = false;
    bool                        weight_approximated = false;
    bool                        simulated_bold = false;
    bool                        variable_capable = false;
    std::wstring                diagnostic{};

    [[nodiscard]] AxisRangeInfo const* find_axis(std::uint32_t tag) const noexcept;
    [[nodiscard]] bool same_content(ResolvedTextStyle const& other) const noexcept;
};

inline bool operator==(ResolvedTextStyle const& lhs, ResolvedTextStyle const& rhs) noexcept { return lhs.same_content(rhs); }

using StyleRef = std::shared_ptr<ResolvedTextStyle const>;

struct TextRequest {
    StyleRef                      style{};
    TextOverflow                  overflow = TextOverflow::Clip;
    ParagraphDirection            direction = ParagraphDirection::Auto;
    std::optional<TextAlign>      text_align{};
    std::optional<ParagraphAlign> paragraph_align{};
    bool operator==(TextRequest const&) const = default;
};

struct FontFaceCapability {
    unsigned                   weight = 400U;
    unsigned                   stretch = 5U;
    bool                       simulated_bold = false;
    std::vector<AxisRangeInfo> axes{};
    bool operator==(FontFaceCapability const&) const = default;
};

struct FontFamilyCapability {
    std::wstring                    canonical_name{};
    std::wstring                    localized_name{};
    std::vector<std::wstring>       aliases{};
    FamilyModel                     model = FamilyModel::Typographic;
    std::vector<FontFaceCapability> faces{};
    std::vector<AxisRangeInfo>      union_axes{};
    bool                            has_variations = false;

    [[nodiscard]] AxisRangeInfo const* find_axis(std::uint32_t tag) const noexcept;
    bool operator==(FontFamilyCapability const&) const = default;
};

struct SyntheticCatalogSpec {
    std::uint64_t                     generation = 1;
    bool                              axis_api_available = true;
    std::vector<FontFamilyCapability> families{};
};

// Queries and manages the DirectWrite local font catalog.
void refresh_font_catalog();
[[nodiscard]] std::uint64_t font_catalog_generation();
[[nodiscard]] std::vector<FontFamilyCapability> installed_font_families();
[[nodiscard]] std::optional<FontFamilyCapability> find_installed_family(std::wstring_view name);
[[nodiscard]] std::optional<std::wstring> detect_installed_sf_family();
[[nodiscard]] bool has_installed_family(std::wstring_view name);

// Probes Segoe Fluent Icons, then Segoe MDL2 Assets for a specific code point.
struct SymbolResolution {
    StyleRef     style{};
    wchar_t      codepoint = L'\0';
    bool         has_glyph = false;
    std::wstring family{};
};
[[nodiscard]] SymbolResolution resolve_symbol_glyph(wchar_t codepoint, float token_em_dip, bool center = true);

// System OS text scale (Windows UISettings.TextScaleFactor).
[[nodiscard]] float system_text_scale() noexcept;
[[nodiscard]] bool system_text_scale_available() noexcept;
void notify_system_text_scale(float scale, bool available) noexcept;
void set_system_text_scale_override_for_testing(std::optional<float> scale) noexcept;

// Resolves and interns immutable text styles against the live DirectWrite catalog.
[[nodiscard]] StyleRef resolve_text_style(TextRole role, TypographyProfile const& host = {},
                                          TypographyProfile const* subtree_override = nullptr, RoleOverride const* role_override = nullptr,
                                          std::optional<float> explicit_system_scale = std::nullopt);

[[nodiscard]] StyleRef resolve_icon_style(float token_em_dip, bool center = true, TypographyProfile const& host = {});

// Pure deterministic resolver entry point for synthetic capability testing.
[[nodiscard]] StyleRef resolve_text_style_synthetic(SyntheticCatalogSpec const& catalog, TextRole role, TypographyProfile const& host = {},
                                                    TypographyProfile const* subtree_override = nullptr,
                                                    RoleOverride const* role_override = nullptr, float system_scale = 1.F);
} // namespace tajs::ui
