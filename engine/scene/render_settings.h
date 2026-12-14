#pragma once

#include "engine/core/settings.h"
#include "engine/entity_graph/entity_graph.h"
#include "engine/scene/diagnostics_settings.h"
#include "engine/scene/ray_settings.h"

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace tajs::scene {
enum class PrimaryVisibility { Raster, VisibilityBuffer, SoftwareRay };
enum class DescriptorBinding { Automatic, Bounded };
enum class RayGeometryMode { Rebuild, Refit, SplitDeformations };
enum class RenderQuality { Custom, Low, Balanced, High };
inline constexpr std::array<std::string_view, 4> render_quality_names{"custom", "low", "balanced", "high"};
enum class LightingTransport { Composable, Path };
enum class DirectLightSampling { Exhaustive, Reservoir, ReservoirReuse, SpatialReservoir };
inline constexpr std::array<std::string_view, 4> direct_light_sampling_names{"exhaustive", "reservoir", "reservoir_reuse",
                                                                             "spatial_reservoir"};
enum class ShadowMethod { Hard, Filtered, ContactHardening, RayTraced, Off, Hybrid };
enum class AmbientOcclusionMethod { ScreenSpace, RayTraced };
enum class SpecularIndirect { Environment, ScreenSpace, Hybrid, RayTraced, Off };
inline constexpr std::array<std::string_view, 5> specular_indirect_names{"environment", "screen_space", "hybrid", "ray_traced", "off"};
[[nodiscard]] constexpr bool traces_specular(SpecularIndirect method) {
    return method == SpecularIndirect::Hybrid || method == SpecularIndirect::RayTraced;
}
[[nodiscard]] constexpr bool uses_scene_reflections(SpecularIndirect method) {
    return method == SpecularIndirect::ScreenSpace || traces_specular(method);
}
enum class DiffuseIndirect { Environment, Probes, Off, ScreenSpace, Coordinated };
inline constexpr std::array<std::string_view, 5> diffuse_indirect_names{"environment", "probes", "off", "screen_space", "coordinated"};
[[nodiscard]] constexpr bool uses_diffuse_probes(DiffuseIndirect method) {
    return method == DiffuseIndirect::Probes || method == DiffuseIndirect::Coordinated;
}
[[nodiscard]] constexpr bool uses_screen_diffuse(DiffuseIndirect method) {
    return method == DiffuseIndirect::ScreenSpace || method == DiffuseIndirect::Coordinated;
}
// Shared by Play extraction, project dependency hints and Final publication.
// A nonzero budget smaller than a whole probe cannot admit any probe queries.
inline constexpr unsigned rays_per_probe_update = 6U * 8U;
[[nodiscard]] constexpr bool admits_probe_update(unsigned ray_budget) { return !ray_budget || ray_budget >= rays_per_probe_update; }
[[nodiscard]] constexpr bool has_analytic_receiver(bool diffuse, bool specular, bool transmission, bool back_transmission) {
    return diffuse || specular || (transmission && back_transmission);
}
[[nodiscard]] constexpr bool lighting_uses_rays(ShadowMethod shadows, DiffuseIndirect diffuse, SpecularIndirect specular,
                                                bool ray_occlusion, unsigned ray_budget) {
    bool const admitted = uses_diffuse_probes(diffuse) && admits_probe_update(ray_budget);
    return shadows == ShadowMethod::RayTraced || shadows == ShadowMethod::Hybrid || admitted || traces_specular(specular) ||
           (ray_occlusion && diffuse != DiffuseIndirect::Off && !uses_screen_diffuse(diffuse));
}
enum class ReconstructionMethod { None, TemporalAA, Fsr };
enum class FsrQuality : unsigned { NativeAA = 1, Quality, Balanced, Performance, UltraPerformance };
enum class FsrFallback { None, TemporalAA };

struct RenderSettings {
    static constexpr float    min_exposure_ev = -24;
    static constexpr float    max_exposure_ev = 24;
    static constexpr float    min_ao_radius = 0.0001F;
    static constexpr float    max_ao_radius = 10;
    static constexpr float    min_ao_intensity = 0;
    static constexpr float    max_ao_intensity = 6;
    static constexpr float    min_ssil_radius = 0.001F;
    static constexpr float    max_ssil_radius = 100;
    static constexpr float    min_reflection_range = 0.001F;
    static constexpr float    max_reflection_range = 100;
    static constexpr float    min_shadow_filter_scale = 0.25F;
    static constexpr float    max_shadow_filter_scale = 4;
    static constexpr float    min_hybrid_shadow_distance_m = 0.01F;
    static constexpr float    max_hybrid_shadow_distance_m = 1000;
    static constexpr float    default_hybrid_shadow_distance_m = 12;
    static constexpr unsigned default_path_samples = 32;
    static constexpr unsigned default_path_bounces = 3;
    static constexpr unsigned max_path_samples = 1U << 20;
    static constexpr unsigned max_path_bounces = 64;
    static constexpr float    min_path_samples_per_frame = 0.01F;
    static constexpr unsigned max_path_samples_per_frame = 32;
    // Existing capture limits remain source-compatible while their callers migrate.
    static constexpr unsigned default_reference_samples = default_path_samples;
    static constexpr unsigned default_reference_bounces = default_path_bounces;
    static constexpr unsigned max_reference_samples = max_path_samples;
    static constexpr unsigned max_reference_bounces = max_path_bounces;
    static constexpr unsigned max_reference_samples_per_frame = max_path_samples_per_frame;
    static constexpr float    min_probe_spacing = 0.25F;
    static constexpr float    max_probe_spacing = 32;
    static constexpr float    min_probe_radius = 0.5F;
    static constexpr float    max_probe_radius = 128;
    static constexpr float    min_probe_strength = 0;
    static constexpr float    max_probe_strength = 4;
    static constexpr unsigned max_probe_updates_per_frame = 512;
    static constexpr unsigned max_shadow_updates_per_frame = 2048;

    RenderQuality geometry_detail = RenderQuality::Custom;
    RenderQuality shadow_updates = RenderQuality::Custom;
    RenderQuality indirect_work = RenderQuality::Custom;
    unsigned      shadow_update_budget = 0;
    unsigned      indirect_ray_budget = 0;
    bool          directional_shadow_pages = false;

    PrimaryVisibility      primary_visibility = PrimaryVisibility::Raster;
    DescriptorBinding      descriptor_binding = DescriptorBinding::Automatic;
    RayGeometryMode        ray_geometry_mode = RayGeometryMode::Rebuild;
    RayBuildMethod         ray_build_method = RayBuildMethod::Median;
    RayTraversalMethod     ray_traversal = RayTraversalMethod::Binary;
    bool                   async_software_blas = false;
    RayBuildMethod         ray_instance_builder = RayBuildMethod::Median;
    unsigned               ray_instance_rebuild_percent = 0;
    bool                   split_ray_triangles = false;
    bool                   gpu_binary_bvh = RayBuildSettings{}.gpu_binary;
    bool                   gpu_frustum_culling = true;
    bool                   gpu_occlusion_culling = false;
    bool                   gpu_shadow_culling = true;
    bool                   wave_culling = true;
    float                  static_mesh_lod_error_pixels = 0;
    bool                   terrain_cell_proxies = false;
    bool                   mesh_cluster_culling = false;
    unsigned               mesh_page_budget_kib = 0;
    unsigned               material_mip_upload_kib = 0;
    bool                   gpu_particle_instances = false;
    LightingTransport      lighting_transport = LightingTransport::Composable;
    bool                   surface_emission = true;
    bool                   direct_diffuse = true;
    bool                   direct_specular = true;
    bool                   environment_lighting = true;
    bool                   visible_background = true;
    bool                   transmission = true;
    bool                   participating_media = true;
    ShadowMethod           shadow_method = ShadowMethod::Hard;
    float                  shadow_filter_scale = 1;
    float                  hybrid_shadow_distance_m = default_hybrid_shadow_distance_m;
    bool                   paged_local_shadows = false;
    bool                   ao_enabled = true;
    AmbientOcclusionMethod ao_method = AmbientOcclusionMethod::ScreenSpace;
    float                  ao_radius = 1.15F;
    float                  ao_intensity = 2.4F;
    DiffuseIndirect        diffuse_indirect = DiffuseIndirect::Environment;
    float                  ssil_radius = 3;
    float                  ssil_strength = 1;
    float                  probe_spacing = 1.25F;
    float                  probe_radius = 12;
    float                  probe_strength = 1;
    unsigned               probe_updates_per_frame = 64;
    SpecularIndirect       specular_indirect = SpecularIndirect::Environment;
    float                  reflection_range = 28;
    unsigned               path_sample_limit = default_path_samples;
    unsigned               path_max_bounces = default_path_bounces;
    float                  path_samples_per_frame = 1;
    float                  path_phase_target_ms = 0;
    bool                   path_denoise = false;
    bool                   mesh_light_sampling = false;
    bool                   spectral_absorption = false;
    DirectLightSampling    direct_light_sampling = DirectLightSampling::Exhaustive;
    bool                   path_continuous = false;
    ReconstructionMethod   reconstruction_method = ReconstructionMethod::None;
    FsrQuality             fsr_quality = FsrQuality::Quality;
    FsrFallback            fsr_fallback = FsrFallback::None;
    float                  fsr_sharpness = 0.2F;
    bool                   frame_generation = false;
    float                  exposure_ev = 0;
    bool                   eye_adaptation = false;
    float                  light_half_life_s = 0.25F;
    float                  dark_half_life_s = 1.5F;
    float                  low_light_desaturation = 0.75F;
    float                  camera_near_m = Camera::near_clip;
    float                  camera_far_m = Camera::far_clip;

    [[nodiscard]] CameraClipping camera_clipping() const { return {camera_near_m, camera_far_m}; }
    [[nodiscard]] bool has_direct_receiver() const { return has_analytic_receiver(direct_diffuse, direct_specular, transmission, true); }
    [[nodiscard]] bool final_uses_rays() const {
        return lighting_transport == LightingTransport::Path || primary_visibility == PrimaryVisibility::SoftwareRay ||
               lighting_uses_rays(has_direct_receiver() ? shadow_method : ShadowMethod::Off, diffuse_indirect, specular_indirect,
                                  environment_lighting && ao_enabled && ao_method == AmbientOcclusionMethod::RayTraced,
                                  indirect_work == RenderQuality::Custom ? indirect_ray_budget : 0U);
    }
    [[nodiscard]] RayBuildSettings ray_build() const {
        return {ray_build_method,    ray_traversal, async_software_blas, ray_instance_builder, ray_instance_rebuild_percent,
                split_ray_triangles, gpu_binary_bvh};
    }

    bool operator==(RenderSettings const&) const = default;
};

enum class RenderSettingGroup {
    Geometry,
    Shadows,
    GlobalIllumination,
    Reflections,
    AmbientOcclusion,
    PathTransport,
    Reconstruction,
    Presentation,
    Display,
    Implementation,
    Camera,
    Lighting,
    Quality
};

struct RenderSettingDefinition : core::SettingDefinition {
    RenderSettingGroup group{};
    core::SettingValue (*get)(RenderSettings const& settings);
    void (*set)(RenderSettings& settings, core::SettingValue const& value);
    core::SettingChoices choice_labels{};
};

struct ProjectRenderSettings {
    RenderSettings      values;
    DiagnosticsSettings diagnostics;
    bool operator==(ProjectRenderSettings const&) const = default;
};

std::span<RenderSettingDefinition const> render_setting_schema();
core::SettingValue render_setting_value(RenderSettings const& settings, std::size_t index);
bool render_setting_is_default(RenderSettings const& settings, std::size_t index);
// Project-level dependencies for Final lighting. Per-view diagnostics and
// hardware fallbacks belong to the frame plan. Inactive values stay editable.
std::string_view render_setting_inactive_reason(RenderSettings const& settings, std::string_view key);
void validate_render_settings(RenderSettings const& settings);
void validate_project_render_settings(ProjectRenderSettings const& settings);

// A missing value resets this concrete project value to its shipped default.
bool edit_render_setting(RenderSettings& settings, std::string_view key, std::optional<std::string_view> value);

std::string encode_render_settings(RenderSettings const& settings);
RenderSettings decode_render_settings(std::string_view source);
} // namespace tajs::scene
