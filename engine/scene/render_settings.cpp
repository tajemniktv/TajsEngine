#include "engine/scene/render_settings.h"

#include "engine/scene/units.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <stdexcept>
#include <type_traits>

namespace tajs::scene {
namespace {

using Group = RenderSettingGroup;
using Settings = RenderSettings;

constexpr std::array<RenderSettingDefinition, render_setting_count> schema{{
    {"shadow_technique", "Shadow technique", "Selects the directional shadow method.", Group::Lighting,
     &Settings::shadow_technique, {}, 0, Settings::max_shadow_technique},
    {"ambient_occlusion", "Ambient occlusion", "Darkens contact regions where surrounding geometry reduces lighting.",
     Group::Indirect, &Settings::ambient_occlusion},
    {"screen_reflections", "Screen-space reflections", "Traces reflections against the current view.",
     Group::Indirect, &Settings::screen_reflections},
    {"exposure_ev", "Exposure", "Applies an exposure offset to the displayed image.", Group::Display,
     &Settings::exposure_ev, "EV", Settings::min_exposure_ev, Settings::max_exposure_ev},
    {"ao_radius_m", "AO radius", "Maximum distance used by ambient occlusion.", Group::Indirect,
     &Settings::ao_radius, "m", Settings::min_ao_radius, Settings::max_ao_radius},
    {"ao_intensity", "AO strength", "Scales ambient occlusion in lighting.", Group::Indirect,
     &Settings::ao_intensity, {}, Settings::min_ao_intensity, Settings::max_ao_intensity},
    {"reflection_range_m", "Reflection distance", "Maximum distance used by screen-space reflections.", Group::Indirect,
     &Settings::reflection_range, "m", Settings::min_reflection_range, Settings::max_reflection_range},
    {"reflection_strength", "Reflection strength", "Scales the reflection contribution in lighting.", Group::Indirect,
     &Settings::reflection_strength, {}, Settings::min_reflection_strength, Settings::max_reflection_strength},
    {"shadow_filter_scale", "Shadow filter scale", "Scales the filter used by filtered and soft shadows.", Group::Lighting,
     &Settings::shadow_filter_scale, {}, Settings::min_shadow_filter_scale, Settings::max_shadow_filter_scale},
    {"gpu_frustum_culling", "GPU frustum culling", "Culls objects outside the camera frustum on the GPU.", Group::Geometry,
     &Settings::gpu_frustum_culling},
    {"reference_samples", "Sample limit", "Maximum samples per pixel in Path Reference.", Group::Reference,
     &Settings::reference_samples, {}, 1, Settings::max_reference_samples},
    {"reference_bounces", "Maximum bounces", "Maximum scattering bounces in Path Reference.", Group::Reference,
     &Settings::reference_bounces, {}, 1, Settings::max_reference_bounces},
    {"ray_ambient_occlusion", "Ray-traced AO", "Uses ray tracing for ambient occlusion when enabled and available.",
     Group::Indirect, &Settings::ray_ambient_occlusion},
    {"hybrid_reflections", "Ray-traced reflection fallback", "Traces reflections that miss the screen-space data.",
     Group::Indirect, &Settings::hybrid_reflections},
    {"temporal_antialiasing", "Temporal anti-aliasing", "Accumulates previous frames to reduce raster aliasing.",
     Group::Display, &Settings::temporal_antialiasing},
    {"diffuse_probes", "Diffuse probes", "Estimates indirect lighting from a grid of probes.",
     Group::Indirect, &Settings::diffuse_probes},
    {"probe_spacing_m", "Probe spacing", "Distance between adjacent diffuse probes.", Group::Indirect,
     &Settings::probe_spacing, "m", Settings::min_probe_spacing, Settings::max_probe_spacing},
    {"probe_radius_m", "Probe trace radius", "Maximum trace distance of a diffuse probe.", Group::Indirect,
     &Settings::probe_radius, "m", Settings::min_probe_radius, Settings::max_probe_radius},
    {"probe_strength", "Probe strength", "Scales the diffuse probe contribution.", Group::Indirect,
     &Settings::probe_strength, {}, Settings::min_probe_strength, Settings::max_probe_strength},
}};

std::string_view trim(std::string_view text) {
    constexpr std::string_view whitespace = " \t\r\n";
    const auto first = text.find_first_not_of(whitespace);
    return first == text.npos ? std::string_view{} : text.substr(first, text.find_last_not_of(whitespace) - first + 1);
}

template<class T>
void validate_value(const RenderSettingDefinition &setting, T value) {
    if constexpr (!std::is_same_v<T, bool>) {
        const auto number = static_cast<double>(value);
        if (!std::isfinite(number) || number < setting.minimum || number > setting.maximum) {
            throw std::invalid_argument(std::format("{} must be between {} and {}.", setting.label,
                                                    setting.minimum, setting.maximum));
        }
    }
}

template<class T>
T parse(const RenderSettingDefinition &setting, std::string_view text) {
    text = trim(text);
    if constexpr (std::is_same_v<T, bool>) {
        if (text == "true" || text == "false") return text == "true";
        throw std::invalid_argument("Enter true or false.");
    } else {
        if constexpr (std::is_same_v<T, float>) {
            if (setting.unit == "m") return parse_distance_meters(text);
        }
        if (text.starts_with('+')) {
            text.remove_prefix(1);
            if (text.starts_with('-')) throw std::invalid_argument("Enter a number in range.");
        }
        if (text.empty()) throw std::invalid_argument("Enter a number.");
        T value{};
        const auto end = text.data() + text.size();
        const auto [last, error] = std::from_chars(text.data(), end, value);
        if (error != std::errc{} || last != end) throw std::invalid_argument("Enter a number in range.");
        return value;
    }
}

void resolve_layer(EffectiveRenderSettings &settings, const RenderSettingsLayer &layer, RenderSettingScope scope) {
    settings.values = apply_render_settings_layer(settings.values, layer);
    for (std::size_t i = 0; i < schema.size(); ++i) {
        if (layer.fields.test(i)) settings.scopes[i] = scope;
    }
}

} // namespace

const std::array<RenderSettingDefinition, render_setting_count> &render_setting_schema() { return schema; }

bool RenderSettingsLayer::operator==(const RenderSettingsLayer &other) const {
    if (fields != other.fields) return false;
    for (std::size_t i = 0; i < schema.size(); ++i) {
        if (fields.test(i) && render_setting_value(values, i) != render_setting_value(other.values, i)) return false;
    }
    return true;
}

std::string_view render_setting_scope_name(RenderSettingScope scope) {
    constexpr std::array names{"engine_default", "project", "quality_profile", "level"};
    return names.at(static_cast<std::size_t>(scope));
}

RenderSettingScalar render_setting_value(const RenderSettings &values, std::size_t index) {
    return std::visit([&](auto member) -> RenderSettingScalar { return values.*member; }, schema.at(index).member);
}

RenderSettings apply_render_settings_layer(RenderSettings base, const RenderSettingsLayer &layer) {
    for (std::size_t i = 0; i < schema.size(); ++i) {
        if (layer.fields.test(i)) std::visit([&](auto field) { base.*field = layer.values.*field; }, schema[i].member);
    }
    return base;
}

EffectiveRenderSettings resolve_render_settings(const ProjectRenderSettings &project, const RenderSettingsLayer &level) {
    EffectiveRenderSettings result;
    resolve_layer(result, project.defaults, RenderSettingScope::Project);
    if (!project.selected_profile.empty()) {
        resolve_layer(result, project.profiles.at(project.selected_profile), RenderSettingScope::QualityProfile);
    }
    resolve_layer(result, level, RenderSettingScope::Level);
    return result;
}

void validate_render_settings(const RenderSettings &settings) {
    for (const auto &entry : schema) {
        std::visit([&](auto member) { validate_value(entry, settings.*member); }, entry.member);
    }
}

void validate_project_render_settings(const ProjectRenderSettings &settings) {
    validate_render_settings(apply_render_settings_layer({}, settings.defaults));
    for (const auto &[name, layer] : settings.profiles) {
        if (trim(name).empty() || trim(name) != name || name.find_first_of("\r\n\t") != name.npos ||
            name.find('\0') != name.npos) {
            throw std::invalid_argument("A quality profile needs a non-empty name on one line.");
        }
        validate_render_settings(apply_render_settings_layer({}, layer));
    }
    if (!settings.selected_profile.empty() && !settings.profiles.contains(settings.selected_profile)) {
        throw std::invalid_argument("The project's selected quality profile does not exist.");
    }
}

bool edit_render_setting(RenderSettingsLayer &layer, std::string_view key, std::optional<std::string_view> value) {
    const auto setting = std::ranges::find(schema, key, &RenderSettingDefinition::key);
    if (setting == schema.end()) throw std::invalid_argument(std::format("Unknown render setting '{}'.", key));
    const auto index = static_cast<std::size_t>(setting - schema.begin());
    const auto authored = layer.fields.test(index);
    return std::visit([&](auto member) {
        auto &field = layer.values.*member;
        using T = std::remove_reference_t<decltype(field)>;
        const auto next = value ? parse<T>(*setting, *value) : RenderSettings{}.*member;
        validate_value(*setting, next);
        const bool changed = authored != value.has_value() || (authored && field != next);
        field = next;
        layer.fields.set(index, value.has_value());
        return changed;
    }, setting->member);
}

bool edit_level_render_setting(LevelDocument &document, const ProjectRenderSettings &project,
                               std::string_view key, std::optional<std::string_view> value) {
    RenderSettingsLayer layer{document.render_settings, document.render_overrides};
    if (!edit_render_setting(layer, key, value)) return false;
    document.render_settings = resolve_render_settings(project, layer).values;
    document.render_overrides = layer.fields;
    return true;
}

void inherit_level_render_settings(LevelDocument &document, const ProjectRenderSettings &project) {
    document.render_settings = resolve_render_settings(project, {document.render_settings, document.render_overrides}).values;
}

} // namespace tajs::scene
