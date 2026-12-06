#include "engine/scene/render_settings.h"

#include "engine/scene/units.h"

#include <algorithm>
#include <format>
#include <stdexcept>
#include <type_traits>

namespace tajs::scene
    {
    namespace
        {
        using Group    = RenderSettingGroup;
        using Settings = RenderSettings;

        constexpr auto authored_scopes = core::SettingScope::Project | core::SettingScope::QualityProfile | core::SettingScope::Level;

        RenderSettingDefinition field(
                std::string_view const key,
                std::string_view const label,
                std::string_view const description,
                Group            group,
                bool Settings::* member,
                bool const       session_override = false
                )
            {
            auto const scopes = session_override ? authored_scopes | core::SettingScope::Session : authored_scopes;
            return {{.key = key, .label = label, .description = description, .scopes = scopes, .default_value = Settings{} .* member}, group, member};
            }

        template <class T> RenderSettingDefinition field(
                std::string_view key,
                std::string_view label,
                std::string_view description,
                Group            group,
                T Settings::*    member,
                std::string_view unit,
                long double const minimum,
                long double      maximum,
                bool const       session_override = false
                )
            {
            auto const scopes = session_override ? authored_scopes | core::SettingScope::Session : authored_scopes;
            return {
                    {
                    key,
                    label,
                    description,
                    scopes,
                    Settings{} .* member,
                    unit,
                    core::SettingRange{.minimum = minimum, .maximum = maximum}
                    },
                    group,
                    member
                    };
            }

        std::array <RenderSettingDefinition, render_setting_count> const schema{
                {
                field(
                      "shadow_technique",
                      "Shadow technique",
                      "Selects the directional shadow method.",
                      Group::Lighting,
                      &Settings::shadow_technique,
                      {},
                      0.0L,
                      static_cast <long double>(Settings::max_shadow_technique),
                      true
                     ),
                field(
                      "ambient_occlusion",
                      "Ambient occlusion",
                      "Darkens contact regions where surrounding geometry reduces lighting.",
                      Group::Indirect,
                      &Settings::ambient_occlusion,
                      true
                     ),
                field(
                      "screen_reflections",
                      "Screen-space reflections",
                      "Traces reflections against the current view.",
                      Group::Indirect,
                      &Settings::screen_reflections,
                      true
                     ),
                field(
                      "exposure_ev",
                      "Exposure",
                      "Applies an exposure offset to the displayed image.",
                      Group::Display,
                      &Settings::exposure_ev,
                      "EV",
                      Settings::min_exposure_ev,
                      Settings::max_exposure_ev
                     ),
                field(
                      "ao_radius_m",
                      "AO radius",
                      "Maximum distance used by ambient occlusion.",
                      Group::Indirect,
                      &Settings::ao_radius,
                      "m",
                      Settings::min_ao_radius,
                      Settings::max_ao_radius
                     ),
                field(
                      "ao_intensity",
                      "AO strength",
                      "Scales ambient occlusion in lighting.",
                      Group::Indirect,
                      &Settings::ao_intensity,
                      {},
                      Settings::min_ao_intensity,
                      Settings::max_ao_intensity
                     ),
                field(
                      "reflection_range_m",
                      "Reflection distance",
                      "Maximum distance used by screen-space reflections.",
                      Group::Indirect,
                      &Settings::reflection_range,
                      "m",
                      Settings::min_reflection_range,
                      Settings::max_reflection_range
                     ),
                field(
                      "reflection_strength",
                      "Reflection strength",
                      "Scales the reflection contribution in lighting.",
                      Group::Indirect,
                      &Settings::reflection_strength,
                      {},
                      Settings::min_reflection_strength,
                      Settings::max_reflection_strength
                     ),
                field(
                      "shadow_filter_scale",
                      "Shadow filter scale",
                      "Scales the filter used by filtered and soft shadows.",
                      Group::Lighting,
                      &Settings::shadow_filter_scale,
                      {},
                      Settings::min_shadow_filter_scale,
                      Settings::max_shadow_filter_scale
                     ),
                field(
                      "gpu_frustum_culling",
                      "GPU frustum culling",
                      "Culls objects outside the camera frustum on the GPU.",
                      Group::Geometry,
                      &Settings::gpu_frustum_culling,
                      true
                     ),
                field(
                      "reference_samples",
                      "Sample limit",
                      "Maximum samples per pixel in Path Reference.",
                      Group::Reference,
                      &Settings::reference_samples,
                      {},
                      1.0L,
                      static_cast <long double>(Settings::max_reference_samples),
                      true
                     ),
                field(
                      "reference_bounces",
                      "Maximum bounces",
                      "Maximum scattering bounces in Path Reference.",
                      Group::Reference,
                      &Settings::reference_bounces,
                      {},
                      1.0L,
                      static_cast <long double>(Settings::max_reference_bounces)
                     ),
                field(
                      "ray_ambient_occlusion",
                      "Ray-traced AO",
                      "Uses ray tracing for ambient occlusion when enabled and available.",
                      Group::Indirect,
                      &Settings::ray_ambient_occlusion
                     ),
                field(
                      "hybrid_reflections",
                      "Ray-traced reflection fallback",
                      "Traces reflections that miss the screen-space data.",
                      Group::Indirect,
                      &Settings::hybrid_reflections
                     ),
                field(
                      "temporal_antialiasing",
                      "Temporal anti-aliasing",
                      "Accumulates previous frames to reduce raster aliasing.",
                      Group::Display,
                      &Settings::temporal_antialiasing
                     ),
                field(
                      "diffuse_probes",
                      "Diffuse probes",
                      "Estimates indirect lighting from a grid of probes.",
                      Group::Indirect,
                      &Settings::diffuse_probes
                     ),
                field(
                      "probe_spacing_m",
                      "Probe spacing",
                      "Distance between adjacent diffuse probes.",
                      Group::Indirect,
                      &Settings::probe_spacing,
                      "m",
                      Settings::min_probe_spacing,
                      Settings::max_probe_spacing
                     ),
                field(
                      "probe_radius_m",
                      "Probe trace radius",
                      "Maximum trace distance of a diffuse probe.",
                      Group::Indirect,
                      &Settings::probe_radius,
                      "m",
                      Settings::min_probe_radius,
                      Settings::max_probe_radius
                     ),
                field(
                      "probe_strength",
                      "Probe strength",
                      "Scales the diffuse probe contribution.",
                      Group::Indirect,
                      &Settings::probe_strength,
                      {},
                      Settings::min_probe_strength,
                      Settings::max_probe_strength
                     ),
                }
                };

        std::string_view trim(std::string_view const text)
            {
            constexpr std::string_view whitespace = " \t\r\n";
            auto const                 first      = text . find_first_not_of(whitespace);
            return first == std::string_view::npos ? std::string_view{} : text . substr(first, text . find_last_not_of(whitespace) - first + 1U);
            }

        void resolve_layer(EffectiveRenderSettings & settings, RenderSettingsLayer const & layer, RenderSettingScope const scope)
            {
            settings . values = apply_render_settings_layer(settings . values, layer);
            for (std::size_t i = 0U; i < schema . size(); ++i)
                {
                if (layer . fields . test(i))
                    {
                    settings . scopes[i] = scope;
                    }
                }
            }
        } // namespace

    std::array <RenderSettingDefinition, render_setting_count> const & render_setting_schema() { return schema; }

    bool RenderSettingsLayer::operator==(RenderSettingsLayer const & other) const
        {
        if (fields != other . fields)
            {
            return false;
            }
        for (std::size_t i = 0U; i < schema . size(); ++i)
            {
            if (fields . test(i) && render_setting_value(values, i) != render_setting_value(other . values, i))
                {
                return false;
                }
            }
        return true;
        }

    std::string_view render_setting_scope_name(RenderSettingScope scope)
        {
        constexpr std::array names{"engine_default", "project", "quality_profile", "level"};
        return names . at(static_cast <std::size_t>(scope));
        }

    RenderSettingScalar render_setting_value(RenderSettings const & values, std::size_t const index)
        {
        return std::visit([&](auto member) -> RenderSettingScalar { return values .* member; }, schema . at(index) . member);
        }

    RenderSettings apply_render_settings_layer(RenderSettings base, RenderSettingsLayer const & layer)
        {
        for (std::size_t i = 0U; i < schema . size(); ++i)
            {
            if (layer . fields . test(i))
                {
                std::visit([&](auto field) { base .* field = layer . values .* field; }, schema[i] . member);
                }
            }
        return base;
        }

    EffectiveRenderSettings resolve_render_settings(ProjectRenderSettings const & project, RenderSettingsLayer const & level)
        {
        EffectiveRenderSettings result;
        resolve_layer(result, project . defaults, RenderSettingScope::Project);
        if (!project . selected_profile . empty())
            {
            resolve_layer(result, project . profiles . at(project . selected_profile), RenderSettingScope::QualityProfile);
            }
        resolve_layer(result, level, RenderSettingScope::Level);
        return result;
        }

    void validate_render_settings(RenderSettings const & settings)
        {
        for (auto const & entry : schema)
            {
            std::visit([&](auto member) { core::validate_setting_value(entry, settings .* member); }, entry . member);
            }
        }

    void validate_project_render_settings(ProjectRenderSettings const & settings)
        {
        validate_render_settings(apply_render_settings_layer({}, settings . defaults));
        for (auto const & [name, layer] : settings . profiles)
            {
            if (trim(name) . empty() || trim(name) != name || name . find_first_of("\r\n\t") != std::string::npos ||
                name . find('\0') != std::string::npos)
                {
                throw std::invalid_argument("A quality profile needs a non-empty name on one line.");
                }
            validate_render_settings(apply_render_settings_layer({}, layer));
            }
        if (!settings . selected_profile . empty() && !settings . profiles . contains(settings . selected_profile))
            {
            throw std::invalid_argument("The project's selected quality profile does not exist.");
            }
        }

    bool edit_render_setting(RenderSettingsLayer & layer, std::string_view key, std::optional <std::string_view> value)
        {
        auto const setting = std::ranges::find(schema, key, &RenderSettingDefinition::key);
        if (setting == schema . end())
            {
            throw std::invalid_argument(std::format("Unknown render setting '{}'.", key));
            }
        auto const index      = static_cast <std::size_t>(setting - schema . begin());
        auto const authored   = layer . fields . test(index);
        auto       next_value = setting -> default_value;
        if (value)
            {
            if (setting -> unit == "m")
                {
                next_value = parse_distance_meters(*value);
                core::validate_setting_value(*setting, next_value);
                }
            else
                {
                next_value = core::parse_setting_value(*setting, *value);
                }
            }
        return std::visit(
                          [&](auto member)
                              {
                              auto & field       = layer . values .* member;
                              using T            = std::remove_reference_t <decltype(field)>;
                              auto const next    = std::get <T>(next_value);
                              bool const changed = authored != value . has_value() || (authored && field != next);
                              field              = next;
                              static_cast <void>(layer . fields . set(index, value . has_value()));
                              return changed;
                              },
                          setting -> member
                         );
        }

    bool edit_level_render_setting(
            LevelDocument &                  document,
            ProjectRenderSettings const &    project,
            std::string_view const           key,
            std::optional <std::string_view> value
            )
        {
        RenderSettingsLayer layer{.values = document . render_settings, .fields = document . render_overrides};
        if (!edit_render_setting(layer, key, value))
            {
            return false;
            }
        document . render_settings  = resolve_render_settings(project, layer) . values;
        document . render_overrides = layer . fields;
        return true;
        }

    void inherit_level_render_settings(LevelDocument & document, ProjectRenderSettings const & project)
        {
        document . render_settings = resolve_render_settings(project, {.values = document . render_settings, .fields = document . render_overrides}) . values;
        }
    } // namespace tajs::scene
