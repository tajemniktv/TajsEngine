#pragma once

#include "engine/core/settings.h"

#include <array>
#include <bitset>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <variant>

namespace tajs::scene {
struct RenderSettings {
    static constexpr unsigned max_shadow_technique = 3;
    static constexpr float    min_exposure_ev = -24;
    static constexpr float    max_exposure_ev = 24;
    static constexpr float    min_ao_radius = 0.0001F;
    static constexpr float    max_ao_radius = 10;
    static constexpr float    min_ao_intensity = 0;
    static constexpr float    max_ao_intensity = 6;
    static constexpr float    min_reflection_range = 0.001F;
    static constexpr float    max_reflection_range = 100;
    static constexpr float    min_reflection_strength = 0;
    static constexpr float    max_reflection_strength = 1;
    static constexpr float    min_shadow_filter_scale = 0.25F;
    static constexpr float    max_shadow_filter_scale = 4;
    static constexpr unsigned default_reference_samples = 32;
    static constexpr unsigned default_reference_bounces = 3;
    static constexpr unsigned max_reference_samples = 4096;
    static constexpr unsigned max_reference_bounces = 8;
    static constexpr unsigned max_reference_samples_per_frame = 16;
    static constexpr float    min_probe_spacing = 0.25F;
    static constexpr float    max_probe_spacing = 32;
    static constexpr float    min_probe_radius = 0.5F;
    static constexpr float    max_probe_radius = 128;
    static constexpr float    min_probe_strength = 0;
    static constexpr float    max_probe_strength = 4;
    static constexpr unsigned max_probe_updates_per_frame = 512;

    unsigned shadow_technique = 0;
    bool     ambient_occlusion = true;
    bool     screen_reflections = false;
    float    exposure_ev = 0;
    float    ao_radius = 1.15F;
    float    ao_intensity = 2.4F;
    float    reflection_range = 28;
    float    reflection_strength = 0.35F;
    float    shadow_filter_scale = 1;
    bool     gpu_frustum_culling = true;
    unsigned reference_samples = default_reference_samples;
    unsigned reference_bounces = default_reference_bounces;
    bool     ray_ambient_occlusion = false;
    bool     hybrid_reflections = false;
    bool     temporal_antialiasing = false;
    bool     diffuse_probes = false;
    float    probe_spacing = 1.25F;
    float    probe_radius = 12;
    float    probe_strength = 1;
    unsigned reference_samples_per_frame = 1;
    bool     reference_denoise = false;
    bool     software_primary = false;
    bool     path_transport = false;
    unsigned probe_updates_per_frame = 64;
    bool     continuous_reference = false;
    bool     visibility_buffer = false;
    bool     gpu_occlusion_culling = false;
    unsigned fsr_quality = 0;
    float    fsr_sharpness = 0.2F;
    bool     frame_generation = false;

    bool operator==(RenderSettings const&) const = default;
};

inline constexpr unsigned render_setting_count = 30;
using RenderSettingMask = std::bitset<render_setting_count>;

enum class RenderSettingGroup {
    Geometry,
    Shadows,
    GlobalIllumination,
    Reflections,
    AmbientOcclusion,
    PathTransport,
    Reconstruction,
    Display
};

enum class RenderSettingScope { EngineDefault, Project, QualityProfile };

using RenderSettingMember = std::variant<bool RenderSettings::*, unsigned RenderSettings::*, float RenderSettings::*>;
using RenderSettingScalar = std::variant<bool, unsigned, float>;

struct RenderSettingDefinition : core::SettingDefinition {
    RenderSettingGroup  group{};
    RenderSettingMember member;
};

struct RenderSettingsLayer {
    RenderSettings    values;
    RenderSettingMask fields;

    bool operator==(RenderSettingsLayer const& other) const;
};

struct ProjectRenderSettings {
    RenderSettingsLayer                                     defaults;
    std::map<std::string, RenderSettingsLayer, std::less<>> profiles;
    std::string                                             selected_profile;

    bool operator==(ProjectRenderSettings const&) const = default;
};

struct EffectiveRenderSettings {
    RenderSettings                                       values;
    std::array<RenderSettingScope, render_setting_count> scopes{};
};

std::array<RenderSettingDefinition, render_setting_count> const& render_setting_schema();
std::string_view render_setting_scope_name(RenderSettingScope scope);
RenderSettingScalar render_setting_value(RenderSettings const& values, std::size_t index);
RenderSettings apply_render_settings_layer(RenderSettings base, RenderSettingsLayer const& layer);
EffectiveRenderSettings resolve_render_settings(ProjectRenderSettings const& project);
void validate_render_settings(RenderSettings const& settings);
void validate_project_render_settings(ProjectRenderSettings const& settings);

// A missing value removes the layer's override. Setting an inherited value explicitly pins it.
bool edit_render_setting(RenderSettingsLayer& layer, std::string_view key, std::optional<std::string_view> value);
} // namespace tajs::scene
