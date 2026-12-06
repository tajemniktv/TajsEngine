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
        RenderSettingGroup  group{};
        RenderSettingMember member;
        };

    struct RenderSettingsLayer
        {
        RenderSettings    values;
        RenderSettingMask fields;

        bool operator==(RenderSettingsLayer const & other) const;
        };

    struct ProjectRenderSettings
        {
        RenderSettingsLayer                                       defaults;
        std::map <std::string, RenderSettingsLayer, std::less <>> profiles;
        std::string                                               selected_profile;

        bool operator==(ProjectRenderSettings const &) const = default;
        };

    struct EffectiveRenderSettings
        {
        RenderSettings                                        values;
        std::array <RenderSettingScope, render_setting_count> scopes{};
        };

    std::array <RenderSettingDefinition, render_setting_count> const & render_setting_schema();
    std::string_view render_setting_scope_name(RenderSettingScope scope);
    RenderSettingScalar render_setting_value(RenderSettings const & values, std::size_t index);
    RenderSettings apply_render_settings_layer(RenderSettings base, RenderSettingsLayer const & layer);
    EffectiveRenderSettings resolve_render_settings(
            ProjectRenderSettings const & project,
            RenderSettingsLayer const &   level = {}
            );
    void validate_render_settings(RenderSettings const & settings);
    void validate_project_render_settings(ProjectRenderSettings const & settings);

    // A missing value removes the layer's override. Setting an inherited value explicitly pins it.
    bool edit_render_setting(RenderSettingsLayer & layer, std::string_view key, std::optional <std::string_view> value);
    bool edit_level_render_setting(
            LevelDocument &                  document,
            ProjectRenderSettings const &    project,
            std::string_view                 key,
            std::optional <std::string_view> value
            );
    void inherit_level_render_settings(LevelDocument & document, ProjectRenderSettings const & project);
    } // namespace tajs::scene
