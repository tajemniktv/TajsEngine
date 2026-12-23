#include "engine/scene/render_settings.h"

#include "engine/core/units.h"

#include <algorithm>
#include <array>
#include <format>
#include <limits>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace tajs::scene {
namespace {
using Group = RenderSettingGroup;
using Settings = RenderSettings;
using Constraint = decltype(core::SettingDefinition::constraint);
constexpr auto project_scope = static_cast<core::SettingScopeMask>(core::SettingScope::Project);

struct Choices {
    core::SettingChoices names;
    core::SettingChoices labels;
    unsigned             first = 0;
};

template <class T> Choices choices() {
    using namespace std::literals;
    if constexpr (std::is_same_v<T, PrimaryVisibility>) {
        static constexpr std::array names{"raster"sv, "software_ray"sv};
        static constexpr std::array labels{"Rasterization"sv, "Ray Tracing"sv};
        return {names, labels};
    } else if constexpr (std::is_same_v<T, DepthPrediction>) {
        static constexpr std::array names{"off"sv, "enabled"sv, "measure"sv, "ordered_prefix"sv};
        static constexpr std::array labels{"Off"sv, "Previous depth"sv, "Previous depth with counters"sv, "Ordered prefix"sv};
        return {names, labels};
    } else if constexpr (std::is_same_v<T, AnalyticLightSelection>) {
        static constexpr std::array names{"none"sv, "receiver_clusters"sv, "uniform_all_hits"sv, "world_all_hits"sv};
        static constexpr std::array labels{"Off"sv, "Receiver clusters"sv, "Uniform at all hits"sv, "World grid at all hits"sv};
        return {names, labels};
    } else if constexpr (std::is_same_v<T, RayGeometryMode>) {
        static constexpr std::array names{"rebuild"sv, "refit"sv, "split_deformations"sv};
        return {names, ray_geometry_labels};
    } else if constexpr (std::is_same_v<T, RayBuildMethod>) {
        return {ray_build_names, ray_build_labels};
    } else if constexpr (std::is_same_v<T, RayTraversalMethod>) {
        return {ray_traversal_names, ray_traversal_labels};
    } else if constexpr (std::is_same_v<T, RenderQuality>) {
        static constexpr std::array labels{"Custom"sv, "Low"sv, "Balanced"sv, "High"sv};
        return {render_quality_names, labels};
    } else if constexpr (std::is_same_v<T, LightingTransport>) {
        static constexpr std::array names{"composable"sv, "path"sv};
        static constexpr std::array labels{"Composable lighting"sv, "Path transport"sv};
        return {names, labels};
    } else if constexpr (std::is_same_v<T, DirectLightSampling>) {
        static constexpr std::array labels{"All lights"sv, "Reservoir"sv, "Reservoir with reuse"sv, "Spatial reservoir"sv};
        return {direct_light_sampling_names, labels};
    } else if constexpr (std::is_same_v<T, ShadowSource>) {
        static constexpr std::array labels{"Shadow maps"sv, "Ray Tracing"sv};
        return {shadow_source_names, labels};
    } else if constexpr (std::is_same_v<T, ShadowFilter>) {
        static constexpr std::array labels{"Hard"sv, "Filtered"sv, "Contact hardening"sv};
        return {shadow_filter_names, labels};
    } else if constexpr (std::is_same_v<T, AmbientOcclusionMethod>) {
        static constexpr std::array names{"screen_space"sv, "ray_traced"sv};
        static constexpr std::array labels{"Screen space"sv, "Ray Tracing"sv};
        return {names, labels};
    } else if constexpr (std::is_same_v<T, SpecularIndirect>) {
        static constexpr std::array labels{"Environment"sv, "Screen space"sv, "Ray Tracing"sv};
        return {std::span(specular_indirect_names).first<static_cast<unsigned>(SpecularIndirect::Off)>(), labels};
    } else if constexpr (std::is_same_v<T, DiffuseIndirect>) {
        static constexpr std::array labels{"Environment"sv, "Diffuse probes"sv, "Screen space"sv};
        return {std::span(diffuse_indirect_names).first<static_cast<unsigned>(DiffuseIndirect::Off)>(), labels};
    } else if constexpr (std::is_same_v<T, ReconstructionMethod>) {
        static constexpr std::array labels{"Temporal AA"sv, "FSR"sv};
        return {reconstruction_method_names, labels};
    } else if constexpr (std::is_same_v<T, FsrQuality>) {
        static constexpr std::array labels{"Native AA"sv, "Quality"sv, "Balanced"sv, "Performance"sv, "Ultra performance"sv};
        return {fsr_quality_names, labels, 1};
    } else {
        static_assert(std::is_same_v<T, FsrFallback>);
        static constexpr std::array labels{"Native unfiltered"sv, "Temporal AA"sv};
        return {fsr_fallback_names, labels};
    }
}

// Dependencies belong to the schema. Filtered controls and inactivity
// reporting must identify the same switch, including cross-group settings.
constexpr std::string_view enable_key(Group group, std::string_view key) {
    if (key == "depth_prediction")
        return "gpu_occlusion_culling";
    if (key == "secondary_entries" || key == "secondary_measure" || key == "secondary_reduce_normals")
        return "secondary_hits";
    if (key == "path_mesh_error_m")
        return "path_fixed_lod";
    if (key == "static_mesh_lod_error_pixels")
        return "static_mesh_lod_enabled";
    if (key == "mesh_page_budget_kib")
        return "mesh_paging_enabled";
    if (key == "material_mip_upload_kib" || key == "material_gpu_budget_mib" || key == "material_cpu_budget_mib")
        return "mip_streaming_enabled";
    if (key == "ray_instance_rebuild_percent")
        return "ray_instance_rebuild_enabled";
    if (key == "path_phase_target_ms" || key == "path_minimum_slots" || key == "path_dead_band" || key == "path_shrink_limit" ||
        key == "path_growth_limit")
        return "path_adaptive_budget";
    if (key == "fsr_sharpness")
        return "fsr_sharpening_enabled";
    if (key == "spectral_absorption")
        return "participating_media";
    if (key == "shadow_updates" || (group == Group::Shadows && key != "shadows_enabled"))
        return "shadows_enabled";
    if (group == Group::Reflections && key != "specular_indirect_enabled")
        return "specular_indirect_enabled";
    if ((group == Group::GlobalIllumination || key.starts_with("probe_") || key.starts_with("ssil_")) && key != "diffuse_indirect_enabled")
        return "diffuse_indirect_enabled";
    if (group == Group::AmbientOcclusion && key != "ao_enabled")
        return "ao_enabled";
    if (group == Group::Reconstruction && key != "reconstruction_enabled")
        return "reconstruction_enabled";
    if (group == Group::Display && key != "eye_adaptation" && key != "exposure_ev")
        return "eye_adaptation";
    return {};
}

template <auto Member>
RenderSettingDefinition field(std::string_view key, std::string_view label, std::string_view description, Group group,
                              std::string_view unit = {}, Constraint constraint = {}) {
    using Value = std::remove_cvref_t<decltype(std::declval<Settings>().*Member)>;
    auto const get = [](Settings const& settings) -> core::SettingValue {
        if constexpr (std::is_enum_v<Value>) {
            auto const names = choices<Value>();
            auto const index = static_cast<unsigned>(settings.*Member) - names.first;
            if (index >= names.names.size()) {
                throw std::invalid_argument("A render method is outside its supported choices.");
            }
            return std::string(names.names[index]);
        } else {
            return settings.*Member;
        }
    };
    auto const set = [](Settings& settings, core::SettingValue const& value) {
        if constexpr (std::is_enum_v<Value>) {
            auto const names = choices<Value>();
            auto const position = std::ranges::find(names.names, std::get<std::string>(value));
            if (position == names.names.end()) {
                throw std::invalid_argument("Unknown render method.");
            }
            settings.*Member = static_cast<Value>(static_cast<unsigned>(position - names.names.begin()) + names.first);
        } else {
            settings.*Member = std::get<Value>(value);
        }
    };
    core::SettingChoices labels;
    if constexpr (std::is_enum_v<Value>) {
        auto const names = choices<Value>();
        constraint = names.names;
        labels = names.labels;
    }
    return {{key, label, description, project_scope, get(Settings{}), unit, constraint}, group, get, set, labels, enable_key(group, key)};
}

std::array const schema{
    field<&Settings::geometry_detail>(
        "geometry_detail", "Geometry detail",
        "Sets the static mesh error and fine page allowance. Custom keeps the Geometry limits. Path Reference uses full detail.",
        Group::Quality),
    field<&Settings::shadow_updates>(
        "shadow_updates", "Shadow updates",
        "Limits dirty map views per frame. Sun projections and one pending local view take priority. Custom uses the Shadows limit.",
        Group::Quality),
    field<&Settings::indirect_work>(
        "indirect_work", "Indirect work",
        "Sets the probe and reflection ray allowances per frame. Custom uses the individual query and probe limits.", Group::Quality),
    field<&Settings::primary_visibility>(
        "primary_visibility", "Primary visibility",
        "Rasterization writes triangle IDs and depth. Ray Tracing uses the software ray backend. Hardware ray tracing is unavailable.",
        Group::Geometry),
    field<&Settings::gpu_frustum_culling>("gpu_frustum_culling", "GPU frustum culling", "Culls objects outside the camera frustum.",
                                          Group::Geometry),
    field<&Settings::gpu_occlusion_culling>("gpu_occlusion_culling", "GPU occlusion culling",
                                            "Use previous depth to predict visible triangles and current depth to recover missed draws.",
                                            Group::Geometry),
    field<&Settings::wave_culling>("wave_culling", "Wave operations for culling",
                                   "Use wave operations to compact visible objects and clusters. Unsupported GPUs use scalar operations.",
                                   Group::Implementation),
    field<&Settings::static_mesh_lod_enabled>("static_mesh_lod_enabled", "CPU comparison: whole-mesh LOD",
                                              "Choose simplified meshes by screen error. Path Reference uses full detail.",
                                              Group::Geometry),
    field<&Settings::static_mesh_lod_error_pixels>("static_mesh_lod_error_pixels", "Static mesh LOD error",
                                                   "Estimated screen error for simplified static meshes. Lower values keep more detail.",
                                                   Group::Geometry, "px", core::SettingRange{0.001, 64}),
    field<&Settings::terrain_cell_proxies>(
        "terrain_cell_proxies", "Distant terrain proxies",
        "Use spare cell memory to show coarse terrain beyond loaded regions. Excludes props and collision.", Group::Geometry),
    field<&Settings::mesh_cluster_culling>("mesh_cluster_culling", "Mesh cluster culling",
                                           "Cull triangle groups in static meshes during raster camera culling.", Group::Geometry),
    field<&Settings::mesh_paging_enabled>("mesh_paging_enabled", "CPU comparison: fixed pages",
                                          "Stream fine pages of large meshes within the selected geometry budget.", Group::Geometry),
    field<&Settings::gpu_geometry>(
        "gpu_geometry", "TajsGeometry GPU detail",
        "Experimental GPU selection enables clustered pages for compatible raster views. Unsupported views use exact geometry.",
        Group::Geometry),
    field<&Settings::mesh_page_budget_kib>("mesh_page_budget_kib", "Detail page budget",
                                           "Fine geometry for large static meshes. Uses the LOD error or 1 px.", Group::Geometry, "KiB",
                                           core::SettingRange{1, 1048576}),
    field<&Settings::mip_streaming_enabled>("mip_streaming_enabled", "Stream texture mips",
                                            "Stream base color, normal, metallic-roughness and occlusion maps in raster views.",
                                            Group::Geometry),
    field<&Settings::material_gpu_budget_mib>(
        "material_gpu_budget_mib", "GPU texture budget",
        "Target material payload per streaming view, including pinned textures and pending promotions. Required coarse and pinned textures can exceed it.",
        Group::Geometry, "MiB", core::SettingRange{1, 1048576}),
    field<&Settings::material_cpu_budget_mib>(
        "material_cpu_budget_mib", "CPU texture cache",
        "Target retained material mip chains per streaming view. Source images and temporary decoding or active transfers are separate.",
        Group::Geometry, "MiB", core::SettingRange{1, 1048576}),
    field<&Settings::material_mip_upload_kib>(
        "material_mip_upload_kib", "Material mip uploads",
        "Maximum finer mip payload per interactive view update. Ray views, captures and alpha coverage always use full textures.",
        Group::Geometry, "KiB", core::SettingRange{1, 1048576}),
    field<&Settings::gpu_particle_instances>(
        "gpu_particle_instances", "GPU particles in Play",
        "Generate opaque instances for one isolated emitter. Mixed scenes, exact queries and unsupported materials use CPU placement.",
        Group::Implementation),
    field<&Settings::shadows_enabled>("shadows_enabled", "Direct shadows",
                                      "Test visibility to analytic lights. Turning this off keeps direct illumination.", Group::Shadows),
    field<&Settings::shadow_method>(
        "shadow_method", "Shadow method",
        "Use cascades for directional lights and local maps for point and spot lights, or trace visibility rays. Contact-hardening maps require a directional light.",
        Group::Shadows),
    field<&Settings::shadow_filter>(
        "shadow_filter", "Shadow map filter",
        "Contact-hardening maps apply to directional lights. Local maps use one tap for Hard and a 3 × 3 filter for both other choices.",
        Group::Shadows),
    field<&Settings::directional_shadow_pages>(
        "directional_shadow_pages", "Directional detail pages",
        "Refine visible sun shadow receivers with a small page cache. Cascades supply missing or invalid coverage.", Group::Shadows),
    field<&Settings::shadow_update_budget>(
        "shadow_update_budget", "Shadow update limit",
        "Dirty map views per frame. Zero refreshes all. Required sun coverage and one pending local view can exceed the limit.",
        Group::Shadows, "views/frame", core::SettingRange{0, Settings::max_shadow_updates_per_frame}),
    field<&Settings::shadow_filter_scale>("shadow_filter_scale", "Filter scale", "Scales filtered and contact-hardening directional maps.",
                                          Group::Shadows, {},
                                          core::SettingRange{Settings::min_shadow_filter_scale, Settings::max_shadow_filter_scale}),
    field<&Settings::gpu_shadow_culling>("gpu_shadow_culling", "GPU shadow culling",
                                         "Cull casters in each updated light view. Views beyond the GPU buffer budget draw all casters.",
                                         Group::Shadows),
    field<&Settings::paged_local_shadows>("paged_local_shadows", "Cache local shadow pages",
                                          "Redraws changed regions of local shadow maps when casters move.", Group::Shadows),
    field<&Settings::diffuse_indirect_enabled>("diffuse_indirect_enabled", "Indirect diffuse",
                                               "Include reflected diffuse light from the environment or other surfaces.",
                                               Group::GlobalIllumination),
    field<&Settings::diffuse_indirect>(
        "diffuse_indirect", "Diffuse indirect method",
        "Choose environment light, diffuse probes or screen-space tracing. Uncovered directions use environment light when enabled.",
        Group::GlobalIllumination),
    field<&Settings::ssil_radius>("ssil_radius_m", "Screen-space radius", "Maximum distance between a receiver and a visible source.",
                                  Group::GlobalIllumination, "m", core::SettingRange{Settings::min_ssil_radius, Settings::max_ssil_radius}),
    field<&Settings::ssil_strength>("ssil_strength", "Screen diffuse coverage",
                                    "Fraction of environment diffuse replaced by confident screen-space samples.", Group::Implementation,
                                    {}, core::SettingRange{0, 1}),
    field<&Settings::probe_spacing>("probe_spacing_m", "Probe spacing", "Distance between adjacent diffuse probes.",
                                    Group::GlobalIllumination, "m",
                                    core::SettingRange{Settings::min_probe_spacing, Settings::max_probe_spacing}),
    field<&Settings::probe_radius>("probe_radius_m", "Probe trace radius", "Maximum trace distance of a diffuse probe.",
                                   Group::GlobalIllumination, "m",
                                   core::SettingRange{Settings::min_probe_radius, Settings::max_probe_radius}),
    field<&Settings::probe_strength>("probe_strength", "Probe radiance scale", "Scales the diffuse probe contribution.",
                                     Group::Implementation, {},
                                     core::SettingRange{Settings::min_probe_strength, Settings::max_probe_strength}),
    field<&Settings::indirect_ray_budget>(
        "indirect_ray_budget", "Indirect ray limit",
        "Maximum probe and reflection intersection queries per frame. Zero removes the shared limit. With reflections, probes get half the whole cells, with one cell minimum if 48 rays fit. Visibility queries are separate.",
        Group::Quality, "rays/frame", core::SettingRange{0, 268435456}),
    field<&Settings::probe_updates_per_frame>("probe_updates_per_frame", "Probe updates per frame",
                                              "Maximum camera-near diffuse probes traced in one frame.", Group::GlobalIllumination, {},
                                              core::SettingRange{1, Settings::max_probe_updates_per_frame}),
    field<&Settings::specular_indirect_enabled>("specular_indirect_enabled", "Indirect specular",
                                                "Include reflected specular light without affecting direct highlights.",
                                                Group::Reflections),
    field<&Settings::specular_indirect>(
        "specular_indirect", "Specular indirect method",
        "Choose environment light, screen-space tracing or ray tracing. Uncovered directions use environment light when enabled.",
        Group::Reflections),
    field<&Settings::reflection_range>("reflection_range_m", "Trace distance", "Maximum distance for scene reflections.",
                                       Group::Reflections, "m",
                                       core::SettingRange{Settings::min_reflection_range, Settings::max_reflection_range}),
    field<&Settings::ao_enabled>("ao_enabled", "Residual ambient visibility", "Estimate occlusion only for environment diffuse lighting.",
                                 Group::AmbientOcclusion),
    field<&Settings::ao_method>("ao_method", "AO method", "Selects the ambient-occlusion estimate.", Group::AmbientOcclusion),
    field<&Settings::ao_radius>("ao_radius_m", "Radius", "Maximum distance used by ambient occlusion.", Group::AmbientOcclusion, "m",
                                core::SettingRange{Settings::min_ao_radius, Settings::max_ao_radius}),
    field<&Settings::ao_intensity>("ao_intensity", "Strength", "Scales ambient occlusion in lighting.", Group::AmbientOcclusion, {},
                                   core::SettingRange{Settings::min_ao_intensity, Settings::max_ao_intensity}),
    field<&Settings::lighting_transport>("lighting_transport", "Lighting transport",
                                         "Selects composable effects or physical path lighting with the chosen primary visibility.",
                                         Group::Lighting),
    field<&Settings::surface_emission>("surface_emission", "Surface emission",
                                       "Show emission on visible surfaces. Mesh light sampling is controlled separately.", Group::Lighting),
    field<&Settings::direct_diffuse>("direct_diffuse", "Direct diffuse", "Include diffuse reflection of direct light.", Group::Lighting),
    field<&Settings::direct_specular>("direct_specular", "Direct specular", "Include direct highlights from reflective material layers.",
                                      Group::Lighting),
    field<&Settings::environment_lighting>("environment_lighting", "Environment lighting",
                                           "Use sky and environment radiance to light the scene and fill uncovered indirect directions.",
                                           Group::Lighting),
    field<&Settings::visible_background>("visible_background", "Visible background",
                                         "Show the sky or environment on camera misses. Lighting is controlled separately.",
                                         Group::Lighting),
    field<&Settings::transmission>("transmission", "Transmission", "Include light transmitted through surfaces.", Group::Lighting),
    field<&Settings::participating_media>(
        "participating_media", "Participating media",
        "Include atmospheric haze in composable lighting and scattering and absorption by media in path lighting.", Group::Lighting),
    field<&Settings::reference_sample_limit>(
        "reference_sample_limit", "Target samples per pixel",
        "Path Reference stops at this sample count. Continuous viewports bypass it. Captures always use a finite target.",
        Group::PathReference, "SPP", core::SettingRange{1, Settings::max_reference_samples}),
    field<&Settings::reference_continuous>(
        "reference_continuous", "Continuous accumulation",
        "Accumulate raw reference samples up to the engine limit in a viewport. Captures still stop at the target.", Group::PathReference),
    field<&Settings::reference_seed>("reference_seed", "Sampling seed",
                                     "Repeatable random stream for native-resolution Path Reference in viewports and captures.",
                                     Group::PathReference, {}, core::SettingRange{0, Settings::max_path_seed}),
    field<&Settings::reference_max_bounces>("reference_max_bounces", "Maximum bounces", "Maximum scattering events per reference path.",
                                            Group::PathReference, {}, core::SettingRange{1, Settings::max_reference_bounces}),
    field<&Settings::reference_wavefront>(
        "reference_wavefront", "Wavefront execution",
        "Queue opaque Compressed8 paths by bounce. Turn off to compare fused compute. Optical transport, all-hit proposals, reservoir reuse and ray counters use fused compute.",
        Group::PathReference),
    field<&Settings::reference_complete_updates>(
        "reference_complete_updates", "Present complete samples",
        "Submit every reference phase before presenting. Turn off to show progress during a sample.", Group::PathReference),
    field<&Settings::reference_progressive_preview>(
        "reference_progressive_preview", "Progressive preview",
        "Refine a coarse image across the view during the first sample. Off shows full-detail tiles as they finish.", Group::PathReference),
    field<&Settings::reference_samples_per_frame>(
        "reference_samples_per_frame", "Samples per pixel per frame",
        "Whole samples per pixel at native resolution. The per-submission scattering budget can limit this rate.", Group::PathReference,
        "SPP/frame", core::SettingRange{1, Settings::max_reference_samples_per_frame}),
    field<&Settings::reference_mesh_light_sampling>(
        "reference_mesh_light_sampling", "Sample emissive meshes",
        "Mix direct samples of emitting triangles with reflected paths in vacuum. Requires at least two reference bounces.",
        Group::PathReference),
    field<&Settings::path_sample_limit>("path_sample_limit", "Target samples per pixel",
                                        "Finite accumulation target. Continuous views ignore this target. Captures always use it.",
                                        Group::PathTransport, "SPP", core::SettingRange{1, Settings::max_path_samples}),
    field<&Settings::path_fixed_lod>(
        "path_fixed_lod", "World-space path LOD",
        "Use one static mesh level per placement for all path rays. Replaces screen-space LOD and paging. Reference stays exact.",
        Group::PathTransport),
    field<&Settings::path_mesh_error_m>(
        "path_mesh_error_m", "Path mesh error",
        "Maximum estimated world-space simplification error. Large tolerances can expose silhouette changes up close.",
        Group::PathTransport, "m", core::SettingRange{0.000001, 100}),
    field<&Settings::path_width>("path_width", "Internal width",
                                 "Base path width before scaling. Zero follows the output. Final width is capped at output width.",
                                 Group::PathTransport, "px", core::SettingRange{0, 16384}),
    field<&Settings::path_height>("path_height", "Internal height",
                                  "Base path height before scaling. Zero follows the output. Final height is capped at output height.",
                                  Group::PathTransport, "px", core::SettingRange{0, 16384}),
    field<&Settings::path_scale>("path_scale", "Internal resolution scale",
                                 "Multiply both base dimensions. Path Reference always uses native output dimensions.",
                                 Group::PathTransport, {}, core::SettingRange{0.01, 1}),
    field<&Settings::path_seed>(
        "path_seed", "Sampling seed",
        "Repeatable random stream for path scattering and light selection. Changing the seed discards accumulated samples.",
        Group::PathTransport, {}, core::SettingRange{0, Settings::max_path_seed}),
    field<&Settings::path_restart_at_target>(
        "path_restart_at_target", "Restart at target",
        "Repeat the finite sample sequence after reaching the target in interactive path lighting. Reference and captures retain the completed image.",
        Group::PathTransport),
    field<&Settings::path_max_bounces>("path_max_bounces", "Maximum bounces",
                                       "Maximum BSDF or phase-scattering events along a path. Enter 1 to 64.", Group::PathTransport, {},
                                       core::SettingRange{1, Settings::max_path_bounces}),
    field<&Settings::path_wavefront>(
        "path_wavefront", "Wavefront execution",
        "Queue opaque Compressed8 paths by bounce. Turn off to compare fused compute. Optical transport, all-hit proposals, reservoir reuse and ray counters use fused compute.",
        Group::PathTransport),
    field<&Settings::path_complete_updates>(
        "path_complete_updates", "Present complete samples",
        "Finish all phases at the selected resolution before presenting. Large views can delay input. Turn off for previews or tiles.",
        Group::PathTransport),
    field<&Settings::path_progressive_preview>(
        "path_progressive_preview", "Progressive preview",
        "Refine a coarse image across the view during the first sample. Off shows full-detail tiles as they finish.", Group::PathTransport),
    field<&Settings::path_samples_per_frame>(
        "path_samples_per_frame", "Samples per pixel per frame",
        "Target rate from 0.01 to 32. Work limits can spread a sample across multiple updates.", Group::PathTransport, "SPP/frame",
        core::SettingRange{Settings::min_path_samples_per_frame, Settings::max_path_samples_per_frame}),
    field<&Settings::path_adaptive_budget>(
        "path_adaptive_budget", "Adaptive path budget",
        "Adjust the next batch from measured path GPU time. Does not change image quality. Reference and captures use fixed work.",
        Group::PathTransport),
    field<&Settings::path_phase_target_ms>("path_phase_target_ms", "Interactive phase target",
                                           "Target GPU time per interactive phase, clamped to at least 0.1 ms.", Group::PathTransport, "ms",
                                           core::SettingRange{0.1, 50}),
    field<&Settings::path_minimum_slots>(
        "path_minimum_slots", "Adaptive floor", "Minimum controller budget before light weighting. Limited by the submission budget.",
        Group::PathTransport, "slots", core::SettingRange{Settings::min_path_slots, Settings::max_path_slots}),
    field<&Settings::path_dead_band>("path_dead_band", "Timing tolerance",
                                     "Keep the budget unchanged when target divided by measured GPU time is within this fraction of one.",
                                     Group::PathTransport, {}, core::SettingRange{0, .5}),
    field<&Settings::path_shrink_limit>("path_shrink_limit", "Minimum budget multiplier",
                                        "Smallest fraction of the current budget retained after a slow sample.", Group::PathTransport, "×",
                                        core::SettingRange{.5, 1}),
    field<&Settings::path_growth_limit>("path_growth_limit", "Maximum budget multiplier", "Largest budget increase after a fast sample.",
                                        Group::PathTransport, "×", core::SettingRange{1, 2}),
    field<&Settings::path_submission_slots>(
        "path_submission_slots", "Path slots per submission",
        "Shared by Path Transport and Path Reference. Lower this to split work into smaller GPU submissions.", Group::Implementation,
        "slots", core::SettingRange{Settings::min_path_slots, Settings::max_path_slots}),
    field<&Settings::path_scattering_slots>("path_scattering_slots", "Scattering slots per pixel",
                                            "Limit samples per update times bounce depth. At least one complete path must fit.",
                                            Group::Implementation, "slots", core::SettingRange{1, Settings::max_path_scattering_slots}),
    field<&Settings::path_light_weight>(
        "path_light_weight", "Exhaustive light cost",
        "Multiply the work charged for each enumerated analytic light. Sampled lighting proposals cost one slot.", Group::Implementation,
        "×", core::SettingRange{1, 16}),
    field<&Settings::path_denoise>("path_denoise", "Denoising",
                                   "Filters the displayed path image while preserving raw accumulated radiance.", Group::PathTransport),
    field<&Settings::mesh_light_sampling>(
        "mesh_light_sampling", "Sample emissive meshes",
        "Mix direct samples of emitting triangles with reflected paths in vacuum. Uses the same bounce limit.", Group::PathTransport),
    field<&Settings::direct_light_sampling>(
        "direct_light_sampling", "Direct light sampling",
        "Reservoir draws eight candidates at the first surface reached before scattering, including through null interfaces. "
        "Reuse can include the previous sample's light. Tables with eight or fewer rows are evaluated exhaustively. "
        "In Final path lighting, Spatial reservoir draws eight candidates from lights in range at each primary and secondary opaque hit "
        "and checks visibility anew. Path Reference always evaluates every eligible analytic light.",
        Group::PathTransport),
    field<&Settings::spectral_absorption>(
        "spectral_absorption", "Spectral absorption",
        "Integrates 471 wavelengths for measured, non-scattering PBRT absorption. Other segments use RGB.", Group::Implementation),
    field<&Settings::path_continuous>(
        "path_continuous", "Continuous accumulation",
        "Keeps interactive path views accumulating up to 1,048,576 samples per pixel. Captures use a finite target.", Group::PathTransport),
    field<&Settings::reconstruction_enabled>("reconstruction_enabled", "Image reconstruction",
                                             "Apply temporal anti-aliasing or upscaling to composable lighting.", Group::Reconstruction),
    field<&Settings::reconstruction_method>("reconstruction_method", "Reconstruction method",
                                            "Temporal AA and FSR apply to composable lighting. Path transport uses its own accumulation.",
                                            Group::Reconstruction),
    field<&Settings::fsr_quality>("fsr_quality", "FSR quality", "Chooses native-resolution anti-aliasing or an upscaling ratio.",
                                  Group::Reconstruction),
    field<&Settings::fsr_fallback>("fsr_fallback", "If FSR is unavailable",
                                   "Selects the reconstruction used when FSR cannot run for this view.", Group::Reconstruction),
    field<&Settings::fsr_sharpening_enabled>("fsr_sharpening_enabled", "FSR sharpening", "Sharpen the reconstructed image.",
                                             Group::Reconstruction),
    field<&Settings::fsr_sharpness>("fsr_sharpness", "FSR sharpness", "Strength of the optional FSR sharpening pass.",
                                    Group::Reconstruction, {}, core::SettingRange{0.001, 1}),
    field<&Settings::frame_generation>("frame_generation", "Frame generation",
                                       "Requires composable lighting, a perspective camera and supported presentation inputs.",
                                       Group::Presentation),
    field<&Settings::exposure_ev>("exposure_ev", "Exposure", "Adjusts display exposure in stops, including after eye adaptation.",
                                  Group::Display, "EV", core::SettingRange{Settings::min_exposure_ev, Settings::max_exposure_ev}),
    field<&Settings::eye_adaptation>("eye_adaptation", "Eye adaptation",
                                     "Adjusts final lighting to the brightness of each view. Reference and diagnostic views stay fixed.",
                                     Group::Display),
    field<&Settings::light_half_life_s>("light_half_life_s", "Light adaptation half-life",
                                        "Time to close half the exposure gap when entering brighter light.", Group::Display, "s",
                                        core::SettingRange{0.01F, 60.F}),
    field<&Settings::dark_half_life_s>("dark_half_life_s", "Dark adaptation half-life",
                                       "Time to close half the gap in shade. Adaptation slows further in very dim light.", Group::Display,
                                       "s", core::SettingRange{0.01F, 60.F}),
    field<&Settings::low_light_desaturation>("low_light_desaturation", "Low-light desaturation",
                                             "Color lost in dark areas after adaptation. Bright lights retain their color.", Group::Display,
                                             {}, core::SettingRange{0, 1}),
    field<&Settings::ray_build_method>(
        "ray_build_method", "Mesh BVH partitioning",
        "Median balances triangle counts. Binned SAH estimates traversal cost. Morton groups nearby triangle centers by a spatial key.",
        Group::Implementation),
    field<&Settings::ray_traversal>("ray_traversal", "Mesh BVH layout", "TajsBVH mesh nodes. Compressed BVH8 uses explicit links.",
                                    Group::Implementation),
    field<&Settings::gpu_binary_bvh>(
        "gpu_binary_bvh", "Build BVH nodes on GPU",
        "Build and refit supported mesh nodes on the GPU. The CPU retains its query tree and supplies topology for BVH8. Unsupported meshes use CPU nodes.",
        Group::Implementation),
    field<&Settings::async_software_blas>(
        "async_software_blas", "Build mesh BVHs in background",
        "Raster views can use fallback lighting during mesh builds and atlas packing. Primary rays, path lighting and captures wait for complete geometry.",
        Group::Implementation),
    field<&Settings::depth_prediction>(
        "depth_prediction", "Depth prediction",
        "Choose the occlusion depth source for composable raster views. Measuring adds a diagnostic snapshot.", Group::Implementation),
    field<&Settings::light_selection>(
        "light_selection", "Analytic light selection",
        "Receiver clusters target direct lighting. All-hit methods require compatible interactive path transport with exhaustive sampling selected.",
        Group::Implementation),
    field<&Settings::reproject_light_proposals>("reproject_light_proposals", "Reproject light proposals",
                                                "Reuse previous light candidates on eligible path surfaces with reservoir reuse.",
                                                Group::Implementation),
    field<&Settings::split_material_resolve>(
        "split_material_resolve", "Split material resolve",
        "Evaluate compact materials before lighting on compatible visibility buffer frames. Requires extra storage.",
        Group::Implementation),
    field<&Settings::secondary_hits>("secondary_hits", "Secondary hit processing",
                                     "Test direct radiance reuse for probes and ray-traced reflections. Requires a compatible consumer.",
                                     Group::Implementation),
    field<&Settings::secondary_entries>("secondary_entries", "Secondary cache entries",
                                        "Rounded down to a power of two. Zero disables reuse.", Group::Implementation, {},
                                        core::SettingRange{0, 65536}),
    field<&Settings::secondary_measure>("secondary_measure", "Measure secondary hits",
                                        "Collect secondary hit events with additional GPU work.", Group::Implementation),
    field<&Settings::secondary_reduce_normals>("secondary_reduce_normals", "Reduce probe normal detail",
                                               "Approximates probe hit normals and disables secondary cache reuse.", Group::Implementation),
    field<&Settings::ray_geometry_mode>(
        "ray_geometry_mode", "Animated ray geometry",
        "Refit reuses the previous pose's hierarchy. Split keeps animated triangles in separate GPU buffers.", Group::Implementation),
    field<&Settings::ray_instance_builder>(
        "ray_instance_builder", "Instance BVH builder",
        "Builds the top-level tree of mesh placements independently of each mesh's internal tree. Movement refits changed branches.",
        Group::Implementation),
    field<&Settings::ray_instance_rebuild_enabled>(
        "ray_instance_rebuild_enabled", "Rebuild after refit",
        "Rebuild the instance hierarchy if its traversal cost grows beyond the threshold. Otherwise keep refitting.",
        Group::Implementation),
    field<&Settings::ray_instance_rebuild_percent>(
        "ray_instance_rebuild_percent", "Instance rebuild threshold",
        "Rebuild after a refit raises the estimated traversal cost by this percentage over the last build.", Group::Implementation, "%",
        core::SettingRange{1, 1000}),
    field<&Settings::split_ray_triangles>(
        "split_ray_triangles", "Separate ray triangle attributes",
        "Keep intersection vertices and shading attributes in separate buffers. Animated meshes in a separate atlas already use this layout.",
        Group::Implementation),
    field<&Settings::camera_near_m>("camera_near_m", "Default near clip", "Near clipping distance for cameras using project defaults.",
                                    Group::Camera, "m",
                                    core::SettingRange{std::numeric_limits<float>::min(), std::numeric_limits<float>::max()}),
    field<&Settings::camera_far_m>("camera_far_m", "Default far clip", "Far clipping distance for cameras using project defaults.",
                                   Group::Camera, "m",
                                   core::SettingRange{std::numeric_limits<float>::min(), std::numeric_limits<float>::max()}),
};
} // namespace

std::span<RenderSettingDefinition const> render_setting_schema() { return schema; }

core::SettingValue render_setting_value(RenderSettings const& settings, std::size_t const index) { return schema.at(index).get(settings); }

bool render_setting_is_default(RenderSettings const& settings, std::size_t const index) {
    auto const& definition = schema.at(index);
    return definition.get(settings) == definition.default_value;
}

void validate_render_settings(RenderSettings const& settings) {
    for (auto const& definition : schema) {
        core::validate_setting_value(definition, definition.get(settings));
    }
    validate_camera_clip(Camera{.near_distance_m = settings.camera_near_m, .far_distance_m = settings.camera_far_m});
}

void validate_project_render_settings(ProjectRenderSettings const& settings) {
    validate_render_settings(settings.values);
    validate_diagnostics_settings(settings.diagnostics);
}

bool edit_render_setting(RenderSettings& settings, std::string_view key, std::optional<std::string_view> value) {
    auto const definition = std::ranges::find(schema, key, &RenderSettingDefinition::key);
    if (definition == schema.end()) {
        throw std::invalid_argument(std::format("Unknown render setting '{}'.", key));
    }
    auto next = definition->default_value;
    if (value) {
        if (definition->unit == "m") {
            next = parse_distance_meters(*value);
            core::validate_setting_value(*definition, next);
        } else {
            next = core::parse_setting_value(*definition, *value);
        }
    }
    if (next == definition->get(settings)) {
        return false;
    }
    definition->set(settings, next);
    return true;
}
} // namespace tajs::scene
