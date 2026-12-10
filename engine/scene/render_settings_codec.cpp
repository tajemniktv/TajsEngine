#include "engine/scene/render_settings.h"

#include "engine/core/document_json.h"

#include <array>
#include <type_traits>

namespace tajs::scene {
namespace {
using namespace document_json;

core::SettingValue read_value(Json const& value, core::SettingValue const& expected) {
    return std::visit(
        [&]<class T>(T const&) -> core::SettingValue {
            if constexpr (std::is_same_v<T, bool>) {
                if (!value.is_boolean()) {
                    throw std::invalid_argument("Expected a boolean render setting.");
                }
                return value.get<bool>();
            } else if constexpr (std::is_same_v<T, unsigned>) {
                return read_unsigned<unsigned>(value);
            } else if constexpr (std::is_same_v<T, float>) {
                return read_number(value);
            } else if constexpr (std::is_same_v<T, std::string>) {
                if (!value.is_string()) {
                    throw std::invalid_argument("Expected a named render method.");
                }
                return value.get<std::string>();
            } else {
                throw std::logic_error("Unsupported render setting storage type.");
            }
        },
        expected);
}

// These are the schema-one values, not the current release's defaults.
struct LegacySettings {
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
    unsigned reference_samples = 32;
    unsigned reference_bounces = 3;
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
};

using LegacyMember = std::variant<bool LegacySettings::*, unsigned LegacySettings::*, float LegacySettings::*>;
struct LegacyDefinition {
    std::string_view                  key;
    LegacyMember                      member;
    std::optional<core::SettingRange> range{};
};

std::array const legacy_schema{
    LegacyDefinition{"shadow_technique", &LegacySettings::shadow_technique, core::SettingRange{0, 3}},
    LegacyDefinition{"ambient_occlusion", &LegacySettings::ambient_occlusion},
    LegacyDefinition{"screen_reflections", &LegacySettings::screen_reflections},
    LegacyDefinition{"exposure_ev", &LegacySettings::exposure_ev, core::SettingRange{-24, 24}},
    LegacyDefinition{"ao_radius_m", &LegacySettings::ao_radius, core::SettingRange{0.0001F, 10}},
    LegacyDefinition{"ao_intensity", &LegacySettings::ao_intensity, core::SettingRange{0, 6}},
    LegacyDefinition{"reflection_range_m", &LegacySettings::reflection_range, core::SettingRange{0.001F, 100}},
    LegacyDefinition{"reflection_strength", &LegacySettings::reflection_strength, core::SettingRange{0, 1}},
    LegacyDefinition{"shadow_filter_scale", &LegacySettings::shadow_filter_scale, core::SettingRange{0.25F, 4}},
    LegacyDefinition{"gpu_frustum_culling", &LegacySettings::gpu_frustum_culling},
    LegacyDefinition{"reference_samples", &LegacySettings::reference_samples, core::SettingRange{1, 4096}},
    LegacyDefinition{"reference_bounces", &LegacySettings::reference_bounces, core::SettingRange{1, 8}},
    LegacyDefinition{"ray_ambient_occlusion", &LegacySettings::ray_ambient_occlusion},
    LegacyDefinition{"hybrid_reflections", &LegacySettings::hybrid_reflections},
    LegacyDefinition{"temporal_antialiasing", &LegacySettings::temporal_antialiasing},
    LegacyDefinition{"diffuse_probes", &LegacySettings::diffuse_probes},
    LegacyDefinition{"probe_spacing_m", &LegacySettings::probe_spacing, core::SettingRange{0.25F, 32}},
    LegacyDefinition{"probe_radius_m", &LegacySettings::probe_radius, core::SettingRange{0.5F, 128}},
    LegacyDefinition{"probe_strength", &LegacySettings::probe_strength, core::SettingRange{0, 4}},
    LegacyDefinition{"reference_samples_per_frame", &LegacySettings::reference_samples_per_frame, core::SettingRange{1, 16}},
    LegacyDefinition{"reference_denoise", &LegacySettings::reference_denoise},
    LegacyDefinition{"software_primary", &LegacySettings::software_primary},
    LegacyDefinition{"path_transport", &LegacySettings::path_transport},
    LegacyDefinition{"probe_updates_per_frame", &LegacySettings::probe_updates_per_frame, core::SettingRange{1, 512}},
    LegacyDefinition{"continuous_reference", &LegacySettings::continuous_reference},
    LegacyDefinition{"visibility_buffer", &LegacySettings::visibility_buffer},
    LegacyDefinition{"gpu_occlusion_culling", &LegacySettings::gpu_occlusion_culling},
    LegacyDefinition{"fsr_quality", &LegacySettings::fsr_quality, core::SettingRange{0, 5}},
    LegacyDefinition{"fsr_sharpness", &LegacySettings::fsr_sharpness, core::SettingRange{0, 1}},
    LegacyDefinition{"frame_generation", &LegacySettings::frame_generation},
};

LegacySettings read_legacy_layer(Json const& value, LegacySettings settings = {}) {
    require_object(value);
    for (auto item = value.begin(); item != value.end(); ++item) {
        auto const definition = std::ranges::find(legacy_schema, item.key(), &LegacyDefinition::key);
        if (definition == legacy_schema.end()) {
            throw std::invalid_argument("Unknown legacy render setting '" + item.key() + "'.");
        }
        std::visit(
            [&](auto member) {
                using T = std::remove_cvref_t<decltype(settings.*member)>;
                core::SettingDefinition boundary{.key = definition->key,
                                                 .label = definition->key,
                                                 .description = {},
                                                 .scopes = 0,
                                                 .default_value = LegacySettings{}.*member};
                if (definition->range) {
                    boundary.constraint = *definition->range;
                }
                auto const scalar = read_value(*item, boundary.default_value);
                core::validate_setting_value(boundary, scalar);
                settings.*member = std::get<T>(scalar);
            },
            definition->member);
    }
    return settings;
}

RenderSettings convert_legacy(LegacySettings const& old) {
    RenderSettings settings{
        .primary_visibility = old.software_primary    ? PrimaryVisibility::SoftwareRay
                              : old.visibility_buffer ? PrimaryVisibility::VisibilityBuffer
                                                      : PrimaryVisibility::Raster,
        .descriptor_binding = DescriptorBinding::Automatic,
        .gpu_frustum_culling = old.gpu_frustum_culling,
        .gpu_occlusion_culling = old.gpu_occlusion_culling,
        .lighting_transport = old.path_transport ? LightingTransport::Path : LightingTransport::Composable,
        .shadow_method = static_cast<ShadowMethod>(old.shadow_technique),
        .shadow_filter_scale = old.shadow_filter_scale,
        .ao_enabled = old.ambient_occlusion,
        .ao_method = old.ray_ambient_occlusion ? AmbientOcclusionMethod::RayTraced : AmbientOcclusionMethod::ScreenSpace,
        .ao_radius = old.ao_radius,
        .ao_intensity = old.ao_intensity,
        .diffuse_indirect = old.diffuse_probes ? DiffuseIndirect::Probes : DiffuseIndirect::Environment,
        .probe_spacing = old.probe_spacing,
        .probe_radius = old.probe_radius,
        .probe_strength = old.probe_strength,
        .probe_updates_per_frame = old.probe_updates_per_frame,
        .reflections_enabled = old.screen_reflections,
        .reflection_method = old.hybrid_reflections ? ReflectionMethod::ScreenSpaceWithRayFallback : ReflectionMethod::ScreenSpace,
        .reflection_range = old.reflection_range,
        .reflection_strength = old.reflection_strength,
        .path_sample_limit = old.reference_samples,
        .path_max_bounces = old.reference_bounces,
        .path_samples_per_frame = static_cast<float>(old.reference_samples_per_frame),
        .path_denoise = old.reference_denoise,
        .path_continuous = old.continuous_reference,
        .reconstruction_method = old.fsr_quality != 0        ? ReconstructionMethod::Fsr
                                 : old.temporal_antialiasing ? ReconstructionMethod::TemporalAA
                                                             : ReconstructionMethod::None,
        .fsr_quality = old.fsr_quality != 0 ? static_cast<FsrQuality>(old.fsr_quality) : FsrQuality::Quality,
        .fsr_fallback = old.temporal_antialiasing ? FsrFallback::TemporalAA : FsrFallback::None,
        .fsr_sharpness = old.fsr_sharpness,
        .frame_generation = old.frame_generation,
        .exposure_ev = old.exposure_ev,
    };
    validate_render_settings(settings);
    return settings;
}

void validate_profile_name(std::string const& name) {
    constexpr std::string_view whitespace = " \t\r\n";
    if (name.empty() || name.find_first_of("\r\n\t") != std::string::npos || name.find('\0') != std::string::npos ||
        name.find_first_not_of(whitespace) != 0 || name.find_last_not_of(whitespace) != name.size() - 1) {
        throw std::invalid_argument("Invalid legacy quality-profile name.");
    }
}
} // namespace

std::string encode_render_settings(RenderSettings const& settings) {
    validate_render_settings(settings);
    auto value = Json::object();
    for (auto const& definition : render_setting_schema()) {
        std::visit(
            [&]<class T>(T const& field) {
                if constexpr (std::is_same_v<T, bool> || std::is_same_v<T, unsigned> || std::is_same_v<T, float> ||
                              std::is_same_v<T, std::string>) {
                    value[definition.key] = field;
                } else {
                    throw std::logic_error("Unsupported render setting storage type.");
                }
            },
            definition.get(settings));
    }
    return value.dump();
}

RenderSettings decode_render_settings(std::string_view const source) {
    auto const value = parse_json(source);
    require_object(value);
    auto const     schema = render_setting_schema();
    RenderSettings settings;
    for (auto item = value.begin(); item != value.end(); ++item) {
        auto const definition = std::ranges::find(schema, item.key(), &RenderSettingDefinition::key);
        if (definition == schema.end()) {
            throw std::invalid_argument("Unknown render setting '" + item.key() + "'.");
        }
        auto const scalar = read_value(*item, definition->default_value);
        core::validate_setting_value(*definition, scalar);
        definition->set(settings, scalar);
    }
    validate_render_settings(settings);
    return settings;
}

RenderSettings migrate_legacy_render_settings(std::string_view const defaults, std::string_view const profiles,
                                              std::string_view const selected_profile) {
    auto       settings = read_legacy_layer(parse_json(defaults));
    auto const layers = parse_json(profiles);
    require_object(layers);
    for (auto const& [name, layer] : layers.items()) {
        validate_profile_name(name);
        static_cast<void>(read_legacy_layer(layer));
    }
    if (!selected_profile.empty()) {
        auto const selected = layers.find(selected_profile);
        if (selected == layers.end()) {
            throw std::invalid_argument("The legacy selected quality profile does not exist.");
        }
        settings = read_legacy_layer(*selected, settings);
    }
    return convert_legacy(settings);
}
} // namespace tajs::scene
