#pragma once

#include "engine/scene/document.h"

#include <string_view>
#include <variant>

namespace tajs::scene {

struct NativeLevel {
    assets::AssetId id;
    std::string name;
    std::uint64_t revision = 1;
    SceneDocument document;
};

struct NativeLevelMetadata {
    assets::AssetId id;
    std::string name;
    std::uint64_t revision;
    std::vector<assets::AssetId> dependencies;
};

struct RenderSettingsLayer {
    RenderSettings values;
    RenderSettingMask fields;
};

struct RenderSettingValue {
    std::string_view key;
    std::variant<bool, unsigned, float> value;
};

std::string encode_render_settings(const RenderSettingsLayer &layer);
RenderSettingsLayer decode_render_settings(std::string_view source);
RenderSettings apply_render_settings_layer(RenderSettings base, const RenderSettingsLayer &layer);
void set_level_render_settings(SceneDocument &document, const RenderSettings &values);
std::array<RenderSettingValue, render_setting_count> list_render_settings(const RenderSettings &values);

std::string encode_native_level(const NativeLevel &level);
NativeLevel decode_native_level(std::string_view source);
NativeLevelMetadata inspect_native_level(std::string_view source);
std::vector<assets::AssetId> inspect_native_level_dependencies(std::string_view source);

// Reusable compositions store the same entity graph without level settings.
std::string encode_native_graph(const SceneDocument &document);
SceneDocument decode_native_graph(std::string_view source);
std::vector<assets::AssetId> inspect_native_graph_dependencies(std::string_view source);
SceneDocument decode_legacy_composition(std::string_view source);

} // namespace tajs::scene
