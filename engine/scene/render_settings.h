#pragma once

#include "engine/core/settings.h"
#include "engine/scene/document.h"

#include <array>
#include <map>
#include <optional>
#include <string_view>
#include <variant>

namespace tajs::scene
    {
    enum class RenderSettingGroup { Lighting, Indirect, Display, Geometry, Reference };

    enum class RenderSettingScope { EngineDefault, Project, QualityProfile, Level };

    using RenderSettingMember = std::variant <bool RenderSettings::*, unsigned RenderSettings::*, float RenderSettings::*>;
    using RenderSettingScalar = std::variant <bool, unsigned, float>;

    struct RenderSettingDefinition : core::SettingDefinition
        {
        RenderSettingGroup  group;
        RenderSettingMember member;
        };

    struct RenderSettingsLayer
        {
        RenderSettings    values;
        RenderSettingMask fields;

        bool operator==(const RenderSettingsLayer & other) const;
        };

    struct ProjectRenderSettings
        {
        RenderSettingsLayer                                       defaults;
        std::map <std::string, RenderSettingsLayer, std::less <>> profiles;
        std::string                                               selected_profile;

        bool operator==(const ProjectRenderSettings &) const = default;
        };

    struct EffectiveRenderSettings
        {
        RenderSettings                                        values;
        std::array <RenderSettingScope, render_setting_count> scopes{};
        };

    const std::array <RenderSettingDefinition, render_setting_count> & render_setting_schema();
    std::string_view render_setting_scope_name(RenderSettingScope scope);
    RenderSettingScalar render_setting_value(const RenderSettings & values, std::size_t index);
    RenderSettings apply_render_settings_layer(RenderSettings base, const RenderSettingsLayer & layer);
    EffectiveRenderSettings resolve_render_settings(
            const ProjectRenderSettings & project,
            const RenderSettingsLayer &   level = {}
            );
    void validate_render_settings(const RenderSettings & settings);
    void validate_project_render_settings(const ProjectRenderSettings & settings);

    // A missing value removes the layer's override. Setting an inherited value explicitly pins it.
    bool edit_render_setting(RenderSettingsLayer & layer, std::string_view key, std::optional <std::string_view> value);
    bool edit_level_render_setting(
            LevelDocument &                  document,
            const ProjectRenderSettings &    project,
            std::string_view                 key,
            std::optional <std::string_view> value
            );
    void inherit_level_render_settings(LevelDocument & document, const ProjectRenderSettings & project);
    } // namespace tajs::scene
