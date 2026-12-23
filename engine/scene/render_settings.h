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
enum class PrimaryVisibility { Raster, SoftwareRay };
enum class DepthPrediction { Off, Enabled, Measure, OrderedPrefix };
enum class AnalyticLightSelection { None, ReceiverClusters, UniformAllHits, WorldAllHits };
enum class RayGeometryMode { Rebuild, Refit, SplitDeformations };
enum class RenderQuality { Custom, Low, Balanced, High };
inline constexpr std::array<std::string_view, 4> render_quality_names{"custom", "low", "balanced", "high"};
enum class LightingTransport { Composable, Path };
enum class DirectLightSampling { Exhaustive, Reservoir, ReservoirReuse, SpatialReservoir };
inline constexpr std::array<std::string_view, 4> direct_light_sampling_names{"exhaustive", "reservoir", "reservoir_reuse",
                                                                             "spatial_reservoir"};
enum class ShadowSource { ShadowMaps, RayTraced };
inline constexpr std::array<std::string_view, 2> shadow_source_names{"shadow_maps", "ray_traced"};
enum class ShadowFilter { Hard, Filtered, ContactHardening };
inline constexpr std::array<std::string_view, 3> shadow_filter_names{"hard", "filtered", "contact_hardening"};
// Off is a resolved frame state. Authored choices exclude that terminal value
// so toggling a contribution never overwrites its estimator.
enum class ShadowMethod { Hard, Filtered, ContactHardening, RayTraced, Off };
[[nodiscard]] constexpr ShadowSource shadow_source(ShadowMethod method) {
    return method == ShadowMethod::RayTraced ? ShadowSource::RayTraced : ShadowSource::ShadowMaps;
}
[[nodiscard]] constexpr ShadowFilter shadow_filter_for(ShadowMethod method) {
    if (method == ShadowMethod::ContactHardening)
        return ShadowFilter::ContactHardening;
    return method == ShadowMethod::Filtered ? ShadowFilter::Filtered : ShadowFilter::Hard;
}
enum class AmbientOcclusionMethod { ScreenSpace, RayTraced };
enum class SpecularIndirect { Environment, ScreenSpace, RayTraced, Off };
inline constexpr std::array<std::string_view, 4> specular_indirect_names{"environment", "screen_space", "ray_traced", "off"};
[[nodiscard]] constexpr bool traces_specular(SpecularIndirect method) { return method == SpecularIndirect::RayTraced; }
[[nodiscard]] constexpr bool uses_scene_reflections(SpecularIndirect method) {
    return method == SpecularIndirect::ScreenSpace || traces_specular(method);
}
enum class DiffuseIndirect { Environment, Probes, ScreenSpace, Off };
inline constexpr std::array<std::string_view, 4> diffuse_indirect_names{"environment", "probes", "screen_space", "off"};
[[nodiscard]] constexpr bool uses_diffuse_probes(DiffuseIndirect method) { return method == DiffuseIndirect::Probes; }
[[nodiscard]] constexpr bool uses_screen_diffuse(DiffuseIndirect method) { return method == DiffuseIndirect::ScreenSpace; }
// Shared by Play extraction, project dependency hints and Final publication.
// A nonzero budget smaller than a whole probe cannot admit any probe queries.
inline constexpr unsigned rays_per_probe_update = 6U * 8U;
[[nodiscard]] constexpr bool admits_probe_update(unsigned ray_budget) { return !ray_budget || ray_budget >= rays_per_probe_update; }
[[nodiscard]] constexpr bool has_analytic_receiver(bool diffuse, bool specular, bool transmission, bool back_transmission) {
    return diffuse || specular || (transmission && back_transmission);
}
enum class ReconstructionMethod { TemporalAA, Fsr };
inline constexpr std::array<std::string_view, 2> reconstruction_method_names{"taa", "fsr"};
inline constexpr std::array<std::string_view, 5> fsr_quality_names{"native_aa", "quality", "balanced", "performance", "ultra_performance"};
inline constexpr std::array<std::string_view, 2> fsr_fallback_names{"none", "taa"};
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
    static constexpr unsigned max_path_slots = 128U * 1024U;
    static constexpr unsigned min_path_slots = 4096U;
    static constexpr unsigned max_path_scattering_slots = 256U;
    static constexpr unsigned default_path_samples = 32;
    static constexpr unsigned default_path_bounces = 3;
    static constexpr unsigned max_path_samples = 1U << 20;
    static constexpr unsigned max_path_seed = (1U << 24) - 1;
    static constexpr unsigned max_path_bounces = 64;
    static constexpr float    min_path_samples_per_frame = 0.01F;
    static constexpr unsigned max_path_samples_per_frame = 32;
    // Both path techniques share the same integration and accumulation limits.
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
    DepthPrediction        depth_prediction = DepthPrediction::Enabled;
    AnalyticLightSelection light_selection = AnalyticLightSelection::None;
    bool                   split_material_resolve = false;
    bool                   secondary_hits = false;
    unsigned               secondary_entries = 4096;
    bool                   secondary_measure = false;
    bool                   secondary_reduce_normals = false;
    bool                   reproject_light_proposals = false;
    RayGeometryMode        ray_geometry_mode = RayGeometryMode::Rebuild;
    RayBuildMethod         ray_build_method = RayBuildSettings{}.build;
    RayTraversalMethod     ray_traversal = RayBuildSettings{}.traversal;
    bool                   async_software_blas = false;
    RayBuildMethod         ray_instance_builder = RayBuildSettings{}.instance_build;
    bool                   ray_instance_rebuild_enabled = false;
    unsigned               ray_instance_rebuild_percent = 50;
    bool                   split_ray_triangles = false;
    bool                   gpu_binary_bvh = RayBuildSettings{}.gpu_binary;
    bool                   gpu_frustum_culling = true;
    bool                   gpu_occlusion_culling = false;
    bool                   gpu_shadow_culling = true;
    bool                   wave_culling = true;
    bool                   static_mesh_lod_enabled = false;
    float                  static_mesh_lod_error_pixels = 1;
    bool                   path_fixed_lod = false;
    float                  path_mesh_error_m = .001F;
    bool                   terrain_cell_proxies = false;
    bool                   mesh_cluster_culling = false;
    bool                   mesh_paging_enabled = false;
    bool                   gpu_geometry = false;
    unsigned               mesh_page_budget_kib = 32768;
    bool                   mip_streaming_enabled = false;
    unsigned               material_mip_upload_kib = 4096;
    unsigned               material_gpu_budget_mib = 2048;
    unsigned               material_cpu_budget_mib = 512;
    bool                   gpu_particle_instances = false;
    LightingTransport      lighting_transport = LightingTransport::Composable;
    bool                   surface_emission = true;
    bool                   direct_diffuse = true;
    bool                   direct_specular = true;
    bool                   environment_lighting = true;
    bool                   visible_background = true;
    bool                   transmission = true;
    bool                   participating_media = true;
    bool                   shadows_enabled = true;
    ShadowSource           shadow_method = ShadowSource::ShadowMaps;
    ShadowFilter           shadow_filter = ShadowFilter::Hard;
    float                  shadow_filter_scale = 1;
    bool                   paged_local_shadows = false;
    bool                   ao_enabled = true;
    AmbientOcclusionMethod ao_method = AmbientOcclusionMethod::ScreenSpace;
    float                  ao_radius = 1.15F;
    float                  ao_intensity = 2.4F;
    bool                   diffuse_indirect_enabled = true;
    DiffuseIndirect        diffuse_indirect = DiffuseIndirect::Environment;
    float                  ssil_radius = 3;
    float                  ssil_strength = 1;
    float                  probe_spacing = 1.25F;
    float                  probe_radius = 12;
    float                  probe_strength = 1;
    unsigned               probe_updates_per_frame = 64;
    bool                   specular_indirect_enabled = true;
    SpecularIndirect       specular_indirect = SpecularIndirect::Environment;
    float                  reflection_range = 28;
    unsigned               path_sample_limit = default_path_samples;
    unsigned               path_seed = 0;
    unsigned               path_width = 0, path_height = 0;
    float                  path_scale = 1.F;
    bool                   path_restart_at_target = false;
    unsigned               path_max_bounces = default_path_bounces;
    float                  path_samples_per_frame = 1;
    bool                   path_complete_updates = true;
    unsigned               path_submission_slots = max_path_slots;
    unsigned               path_scattering_slots = max_path_scattering_slots;
    unsigned               path_light_weight = 1;
    unsigned               path_minimum_slots = min_path_slots;
    float                  path_dead_band = .1F;
    float                  path_shrink_limit = .5F;
    float                  path_growth_limit = 2.F;
    bool                   path_progressive_preview = true;
    bool                   path_wavefront = true;
    bool                   path_adaptive_budget = false;
    float                  path_phase_target_ms = 4;
    bool                   path_denoise = false;
    bool                   mesh_light_sampling = false;
    bool                   spectral_absorption = false;
    DirectLightSampling    direct_light_sampling = DirectLightSampling::Exhaustive;
    bool                   path_continuous = false;
    unsigned               reference_sample_limit = default_reference_samples;
    unsigned               reference_seed = 0;
    unsigned               reference_max_bounces = default_reference_bounces;
    unsigned               reference_samples_per_frame = 1;
    bool                   reference_complete_updates = true;
    bool                   reference_progressive_preview = true;
    bool                   reference_wavefront = true;
    bool                   reference_continuous = false;
    bool                   reference_mesh_light_sampling = false;
    bool                   reconstruction_enabled = false;
    ReconstructionMethod   reconstruction_method = ReconstructionMethod::TemporalAA;
    FsrQuality             fsr_quality = FsrQuality::Quality;
    FsrFallback            fsr_fallback = FsrFallback::None;
    bool                   fsr_sharpening_enabled = true;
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
    [[nodiscard]] ShadowMethod requested_shadows() const {
        if (!shadows_enabled)
            return ShadowMethod::Off;
        if (shadow_method == ShadowSource::RayTraced)
            return ShadowMethod::RayTraced;
        if (shadow_filter == ShadowFilter::ContactHardening)
            return ShadowMethod::ContactHardening;
        return shadow_filter == ShadowFilter::Filtered ? ShadowMethod::Filtered : ShadowMethod::Hard;
    }
    [[nodiscard]] DiffuseIndirect requested_diffuse() const { return diffuse_indirect_enabled ? diffuse_indirect : DiffuseIndirect::Off; }
    [[nodiscard]] SpecularIndirect requested_specular() const {
        return specular_indirect_enabled ? specular_indirect : SpecularIndirect::Off;
    }
    [[nodiscard]] RayBuildSettings ray_build() const {
        return {ray_build_method,
                ray_traversal,
                async_software_blas,
                ray_instance_builder,
                ray_instance_rebuild_enabled ? ray_instance_rebuild_percent : 0U,
                split_ray_triangles,
                gpu_binary_bvh};
    }

    bool operator==(RenderSettings const&) const = default;
};

// A host freezes extraction choices with its project snapshot before simulation starts.
struct RenderExtraction {
    RenderSettings settings;
    bool           compact_particles = false;
    bool           terrain_cell_proxies = false;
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
    Quality,
    PathReference
};

struct RenderSettingDefinition : core::SettingDefinition {
    RenderSettingGroup group{};
    core::SettingValue (*get)(RenderSettings const& settings);
    void (*set)(RenderSettings& settings, core::SettingValue const& value);
    core::SettingChoices choice_labels{};
    std::string_view     enable_key{};
};

struct ProjectRenderSettings {
    RenderSettings      values;
    DiagnosticsSettings diagnostics;
    bool operator==(ProjectRenderSettings const&) const = default;
};

std::span<RenderSettingDefinition const> render_setting_schema();
core::SettingValue render_setting_value(RenderSettings const& settings, std::size_t index);
bool render_setting_is_default(RenderSettings const& settings, std::size_t index);
void validate_render_settings(RenderSettings const& settings);
void validate_project_render_settings(ProjectRenderSettings const& settings);

// A missing value resets this concrete project value to its shipped default.
bool edit_render_setting(RenderSettings& settings, std::string_view key, std::optional<std::string_view> value);

std::string encode_render_settings(RenderSettings const& settings);
RenderSettings decode_render_settings(std::string_view source);
} // namespace tajs::scene
