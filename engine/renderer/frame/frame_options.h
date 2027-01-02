#pragma once

#include "engine/scene/render_settings.h"
#include "engine/renderer/transport/ray_atlas_update.h"
#include "engine/renderer/shadows/shadow_receiver.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace tajs::renderer {
enum class FrameExecution { Wait, Queued };
// Native experiment. Only the diagnostic variant snapshots the first command list.
using scene::DepthPrediction;

using Technique = scene::ShadowMethod;

[[nodiscard]] constexpr bool traces_shadows(Technique technique) { return technique == Technique::RayTraced; }

[[nodiscard]] constexpr bool maps_shadows(Technique technique) { return technique != Technique::Off && technique != Technique::RayTraced; }

enum class Output {
    ShadowMap,
    Visibility,
    Lighting,
    Occlusion,
    Depth,
    Normals,
    Reflections,
    BaseColor,
    Roughness,
    Metallic,
    Emission,
    ProbeDiffuse,
    PathReference,
    MotionVectors,
    SurfaceId,
    Uv0,
    VertexNormal,
    Tangent,
    VisibilityRow,
    PrimitiveId,
    FaceOrientation,
    PageResidency,
    ClusterId,
    ClusterHeight,
    LinearDepth,
    WorldPosition,
    GeometricNormal,
    MaterialId,
    DirectDiffuse,
    DirectSpecular,
    EnvironmentDiffuse,
    EnvironmentSpecular,
    ShadowVisibility,
    IndirectDiffuse,
    IndirectSpecular,
    InvalidValues,
    SceneLuminance,
    PreExposure,
    FinalHdr,
    RayHitDistance,
    TraceType,
    TriangleIdentity,
    SourceCorrespondence
};
inline constexpr std::array attribute_outputs{Output::Uv0, Output::VertexNormal, Output::Tangent};
inline constexpr std::array geometry_shortcuts{Output::Uv0,           Output::VertexNormal, Output::Tangent,
                                               Output::VisibilityRow, Output::PrimitiveId,  Output::FaceOrientation,
                                               Output::PageResidency, Output::ClusterId,    Output::ClusterHeight};
constexpr bool cluster_output(Output value) { return value == Output::ClusterId || value == Output::ClusterHeight; }
constexpr bool visibility_output(Output value) {
    return value == Output::VisibilityRow || value == Output::PrimitiveId || value == Output::FaceOrientation ||
           value == Output::PageResidency || value == Output::SourceCorrespondence || cluster_output(value);
}
constexpr bool attribute_output(Output value) {
    return value == Output::TriangleIdentity || value == Output::Uv0 || value == Output::VertexNormal || value == Output::Tangent ||
           (value >= Output::LinearDepth && value <= Output::MaterialId);
}
constexpr bool trace_output(Output value) { return value == Output::RayHitDistance || value == Output::TraceType; }
constexpr bool radiance_output(Output value) { return value >= Output::InvalidValues && value <= Output::FinalHdr; }
constexpr bool contribution_output(Output value) { return value >= Output::DirectDiffuse && value <= Output::IndirectSpecular; }
constexpr Output output_source(Output value) {
    return trace_output(value) ? Output::Depth : (radiance_output(value) || contribution_output(value)) ? Output::Lighting : value;
}

enum class Stage : unsigned {
    Atmosphere,
    Culling,
    ShadowCulling,
    Shadow,
    LocalShadows,
    DepthPrepass,
    DepthPyramid,
    OcclusionCulling,
    Surface,
    Visibility,
    Occlusion,
    Probes,
    ReceiverLights,
    LocalShadowMask,
    Sky,
    MaterialResolve,
    Lighting,
    Reflections,
    Materials,
    Reference,
    Denoise,
    Composition,
    ViewLayers,
    Reconstruction,
    Upscaling,
    PresentationInputs,
    EyeAdaptation,
    Preview,
    Count
};

struct StageInfo {
    char const*    key;
    wchar_t const* label;
};

inline constexpr std::array stages{
    StageInfo{"atmosphere", L"Atmosphere and sky lighting"},
    StageInfo{"culling", L"Camera culling"},
    StageInfo{"shadow_culling", L"Shadow culling"},
    StageInfo{"shadow", L"Directional shadow maps"},
    StageInfo{"local_shadows", L"Local shadow maps"},
    StageInfo{"depth_prepass", L"Depth prepass"},
    StageInfo{"depth_pyramid", L"Depth pyramid"},
    StageInfo{"occlusion_culling", L"Occlusion culling"},
    StageInfo{"surfaces", L"Surface"},
    StageInfo{"visibility", L"Visibility"},
    StageInfo{"ao", L"Ambient occlusion"},
    StageInfo{"probes", L"Diffuse probes"},
    StageInfo{"receiver_lights", L"Receiver light lists"},
    StageInfo{"local_shadow_mask", L"Local shadow rays"},
    StageInfo{"sky", L"Sky and HDR clear"},
    StageInfo{"material_resolve", L"Split material resolve"},
    StageInfo{"lighting", L"Surface lighting"},
    StageInfo{"reflections", L"Reflections"},
    StageInfo{"materials", L"Material preview"},
    StageInfo{"reference", L"Path reference"},
    StageInfo{"denoise", L"Path denoising"},
    StageInfo{"composition", L"HDR composition"},
    StageInfo{"view_layers", L"View layers"},
    StageInfo{"temporal", L"Temporal resolve"},
    StageInfo{"upscaling", L"FSR upscaling"},
    StageInfo{"presentation_inputs", L"Frame generation inputs"},
    StageInfo{"eye_adaptation", L"Eye adaptation"},
    StageInfo{"preview", L"Display preview"},
};
static_assert(stages.size() == static_cast<unsigned>(Stage::Count));

// Instrumented studies opt in per view. Keep the saved direct-light sampler
// and independent Path Reference separate from these comparisons.
using scene::AnalyticLightSelection;
// Per-view primary normal comparisons. Only raster visibility supplies a footprint.
enum class NormalFilter { Current, Mean, Variance, Shaded };
inline constexpr std::array normal_filter_names{"current", "mean", "variance", "shaded"};

// Packed in indirect_work.w. Bits 0 and 1 choose the decode limit and
// tilt. Bit 2 selects the independent frame instead of either correction.
enum class HemisphereCorrection { Current, LimitXY, Tilt, Both, ViewIndependent };
inline constexpr std::array hemisphere_names{"current", "limit_xy", "tilt", "both", "view_independent"};

// Bits 6-8 of indirect_work.w. Only the raster comparison shaders
// can reconstruct metric chart travel from the winning triangle.
enum class ReliefMode { Current, Limited, Metric, Shadowed, Connected };
inline constexpr std::array relief_names{"current", "limited", "metric", "shadowed", "connected"};

struct NormalComparison {
    NormalFilter         filter = NormalFilter::Current;
    HemisphereCorrection hemisphere = HemisphereCorrection::Current;
    ReliefMode           relief = ReliefMode::Current;
    bool operator==(NormalComparison const&) const = default;
    [[nodiscard]] constexpr bool active() const {
        return filter != NormalFilter::Current || hemisphere != HemisphereCorrection::Current || relief != ReliefMode::Current;
    }
};

enum class IndirectDebug {
    None,
    DiffuseWeights,
    DiffuseRadiance,
    SpecularWeights,
    SpecularRadiance,
    DirectDiffuse,
    DirectSpecular,
    EnvironmentDiffuse,
    EnvironmentSpecular,
    ShadowVisibility
};
inline constexpr std::array<std::string_view, 10> indirect_view_names{
    "none",           "diffuse-weights", "diffuse-radiance",    "specular-weights",     "specular-radiance",
    "direct-diffuse", "direct-specular", "environment-diffuse", "environment-specular", "shadow-visibility"};
constexpr IndirectDebug contribution_mode(Output output) {
    constexpr std::array modes{IndirectDebug::DirectDiffuse,       IndirectDebug::DirectSpecular,   IndirectDebug::EnvironmentDiffuse,
                               IndirectDebug::EnvironmentSpecular, IndirectDebug::ShadowVisibility, IndirectDebug::DiffuseRadiance,
                               IndirectDebug::SpecularRadiance};
    return contribution_output(output) ? modes[static_cast<unsigned>(output) - static_cast<unsigned>(Output::DirectDiffuse)]
                                       : IndirectDebug::None;
}

struct SecondaryHitOptions {
    unsigned entries = 0;
    bool     measure = false;
    bool     reduce_normals = false;
    [[nodiscard]] bool active() const { return entries != 0 || measure || reduce_normals; }
    bool operator==(SecondaryHitOptions const&) const = default;
};

struct FrameOptions {
    Technique               technique = Technique::Hard;
    Output                  output = Output::Lighting;
    bool                    ambient_occlusion = true;
    bool                    ray_ambient_occlusion = false;
    scene::SpecularIndirect specular_indirect = scene::SpecularIndirect::Environment;
    bool                    temporal_antialiasing = false;
    float                   exposure_ev = 0;
    bool                    eye_adaptation = false;
    float                   light_half_life_s = 0.25F;
    float                   dark_half_life_s = 1.5F;
    float                   low_light_desaturation = 0.75F;
    float                   ao_radius = 1.15F;
    float                   ao_intensity = 2.4F;
    unsigned                ray_ao_sample_mask = 0xfffU; // Frame-only selection of fixed hemisphere directions.
    float                   reflection_range = 28;
    float                   shadow_filter_scale = 1;
    bool                    paged_local_shadows = false;
    bool                    gpu_frustum_culling = true;
    bool                    gpu_occlusion_culling = false;
    DepthPrediction         depth_prediction = DepthPrediction::Off;
    bool                    gpu_shadow_culling = true;
    bool                    wave_culling = true;
    float                   static_mesh_lod_error_pixels = 0;
    float                   path_mesh_error_m = 0;
    bool                    terrain_cell_proxies = false;
    bool                    mesh_cluster_culling = false;
    bool                    gpu_geometry = false;
    unsigned                mesh_page_budget_kib = 0;
    // Disable only for controlled measurements of page fallback itself.
    bool recover_mesh_detail = true;
    // Measurement control for testing multiple readers against an identical
    // reduced surface. Never inherited from project or editor settings.
    bool match_camera_geometry = false;
    // Optional camera cut limit in resident leaf commands, shared across
    // placements. Reserves all ancestors. Does not reduce page allocation.
    unsigned                 geometry_detail_commands = ~0U;
    unsigned                 material_mip_upload_kib = 0;
    unsigned                 material_gpu_budget_mib = 2048;
    unsigned                 material_cpu_budget_mib = 512;
    scene::PrimaryVisibility primary_visibility = scene::PrimaryVisibility::Raster;
    // Explicit readback of auxiliary guides after drawing another output.
    bool capture_guides = false;
    // A native depth benchmark can omit the otherwise readable triangle IDs.
    bool depth_only = false;
    // A native readback can consume the compacted list even when the
    // renderer needs only the camera depth and winning triangle IDs.
    bool                                 capture_occlusion_counts = false;
    unsigned                             reference_samples = scene::RenderSettings::default_path_samples;
    bool                                 continuous_reference = false;
    unsigned                             path_seed = 0;
    bool                                 path_uniform_tlas = false;
    unsigned                             path_roulette_max = 95;
    unsigned                             path_roulette_min = 5;
    unsigned                             path_roulette_start = 3;
    unsigned                             path_width = 0, path_height = 0;
    float                                path_scale = 1.F;
    bool                                 path_restart_at_target = false;
    unsigned                             reference_bounces = scene::RenderSettings::default_path_bounces;
    float                                reference_samples_per_frame = 1;
    bool                                 path_wavefront = true;
    bool                                 reference_denoise = false;
    bool                                 mesh_light_sampling = false;
    bool                                 spectral_absorption = false;
    scene::DirectLightSampling           direct_light_sampling = scene::DirectLightSampling::Exhaustive;
    scene::DiffuseIndirect               diffuse_indirect = scene::DiffuseIndirect::Environment;
    float                                ssil_radius = 3;
    float                                ssil_strength = 1;
    float                                probe_spacing = 1.25F;
    float                                probe_radius = 12.0F;
    float                                probe_strength = 1.0F;
    bool                                 path_transport = false;
    unsigned                             probe_updates_per_frame = 64;
    unsigned                             fsr_quality = 0;
    float                                fsr_sharpness = 0.2F;
    bool                                 frame_generation = false;
    scene::RayGeometryMode               ray_geometry_mode = scene::RayGeometryMode::Rebuild;
    scene::RayBuildSettings              ray_build{};
    scene::RenderQuality                 geometry_detail = scene::RenderQuality::Custom;
    scene::RenderQuality                 shadow_updates = scene::RenderQuality::Custom;
    scene::RenderQuality                 indirect_work = scene::RenderQuality::Custom;
    unsigned                             shadow_update_budget = 0;
    bool                                 directional_shadow_pages = false;
    bool                                 reproject_light_proposals = false;
    unsigned                             indirect_ray_budget = 0;
    IndirectDebug                        indirect_debug = IndirectDebug::None;
    unsigned                             debug_light = 0;
    NormalComparison                     normal_comparison{};
    std::optional<ShadowReceiverRequest> shadow_receiver{};
    // First new TajsPT sample, in internal render pixels.
    std::optional<std::array<unsigned, 2>> path_pixel{};
    AnalyticLightSelection                 light_selection = AnalyticLightSelection::None;
    bool                                   split_material_resolve = false;
    SecondaryHitOptions                    secondary{};
    // Host capability, independent of the authored frame generation request.
    bool presentation_supported = true;

    bool surface_emission = true;
    bool direct_diffuse = true;
    bool direct_specular = true;
    bool environment_lighting = true;
    bool visible_background = true;
    bool transmission = true;
    bool participating_media = true;

    // Immutable defaults for view selection and diagnostics. Only the projected
    // request and its resolved products participate in execution and history.
    std::optional<scene::RenderSettings> intent{};

    [[nodiscard]] constexpr bool isolated_depth(bool has_nontriangles) const {
        return depth_only && output == Output::Depth && !capture_guides && visibility_buffer() && !has_nontriangles;
    }
    [[nodiscard]] constexpr bool software_primary() const { return primary_visibility == scene::PrimaryVisibility::SoftwareRay; }
    [[nodiscard]] constexpr bool visibility_buffer() const { return !software_primary(); }
    [[nodiscard]] constexpr bool allows_normal_comparison(Output target) const {
        return !shadow_receiver && (target == Output::DirectSpecular || (target == Output::Lighting && !path_transport));
    }

    [[nodiscard]] constexpr bool supports_relief(ReliefMode mode) const {
        return visibility_buffer() && (mode != ReliefMode::Connected || !maps_shadows(technique));
    }
    [[nodiscard]] constexpr NormalComparison comparison_for(Output target) const {
        if (!allows_normal_comparison(target))
            return {};
        return {software_primary() ? NormalFilter::Current : normal_comparison.filter, normal_comparison.hemisphere,
                supports_relief(normal_comparison.relief) ? normal_comparison.relief : ReliefMode::Current};
    }

    [[nodiscard]] constexpr bool identity_only(bool has_nontriangles) const {
        return (output == Output::SurfaceId || visibility_output(output)) && !capture_guides && visibility_buffer() && !has_nontriangles;
    }
    [[nodiscard]] constexpr bool needs_triangle_decode(bool has_nontriangles) const {
        return visibility_buffer() && output != Output::ShadowMap && !isolated_depth(has_nontriangles) && !identity_only(has_nontriangles);
    }

    // Disabled terms are bits in frame_data.composable_controls. Bits 2..7
    // are reserved for per-pass controls and do not belong in history keys.
    [[nodiscard]] constexpr unsigned contribution_mask() const {
        return (technique == Technique::Off ? 1U : 0U) | (diffuse_indirect == scene::DiffuseIndirect::Off ? 2U : 0U) |
               (!direct_diffuse ? 1U << 8U : 0U) | (!direct_specular ? 1U << 9U : 0U) | (!surface_emission ? 1U << 10U : 0U) |
               (specular_indirect == scene::SpecularIndirect::Off ? 1U << 11U : 0U) | (!environment_lighting ? 1U << 12U : 0U) |
               (!visible_background ? 1U << 13U : 0U) | (!transmission ? 1U << 14U : 0U) | (!participating_media ? 1U << 15U : 0U);
    }
    [[nodiscard]] constexpr bool allows_analytic_lighting(bool back_transmission = true) const {
        return (output == Output::Lighting && !path_transport &&
                (uses_screen_diffuse() || specular_indirect == scene::SpecularIndirect::ScreenSpace)) ||
               scene::has_analytic_receiver(direct_diffuse, direct_specular, transmission, back_transmission);
    }
    [[nodiscard]] constexpr bool has_reflections() const { return scene::uses_scene_reflections(specular_indirect); }
    [[nodiscard]] constexpr bool separate_reflection_source() const {
        return needs_specular_response() && specular_indirect == scene::SpecularIndirect::ScreenSpace &&
               (!surface_emission || !direct_diffuse || !direct_specular || !transmission ||
                (environment_lighting && diffuse_indirect == scene::DiffuseIndirect::Off));
    }
    [[nodiscard]] constexpr bool uses_probes() const { return scene::uses_diffuse_probes(diffuse_indirect); }
    [[nodiscard]] constexpr bool uses_screen_diffuse() const { return scene::uses_screen_diffuse(diffuse_indirect); }
    [[nodiscard]] constexpr bool diffuse_view() const {
        return indirect_debug == IndirectDebug::DiffuseWeights || indirect_debug == IndirectDebug::DiffuseRadiance;
    }
    [[nodiscard]] constexpr bool specular_view() const {
        return indirect_debug == IndirectDebug::SpecularWeights || indirect_debug == IndirectDebug::SpecularRadiance;
    }
    [[nodiscard]] constexpr bool needs_specular_response() const {
        return output == Output::Lighting && !path_transport && (has_reflections() || specular_view());
    }
};

[[nodiscard]] constexpr bool primary_surface_output(Output output) {
    return attribute_output(output) || visibility_output(output) || output == Output::Depth || output == Output::SurfaceId ||
           output == Output::MotionVectors || output == Output::Normals || output == Output::BaseColor || output == Output::Metallic ||
           output == Output::Roughness;
}

[[nodiscard]] inline FrameOptions geometry_fixture_options(Output output) {
    // Transport diagnostics and Path Reference can enable their own providers
    // irrespective of the contribution switches below.
    if (!primary_surface_output(output))
        throw std::invalid_argument("Geometry fixtures require a geometry or surface output");
    FrameOptions frame;
    frame.output = output;
    frame.depth_only = output == Output::Depth;
    frame.technique = Technique::Off;
    frame.ambient_occlusion = false;
    frame.gpu_shadow_culling = false;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.surface_emission = false;
    frame.direct_diffuse = false;
    frame.direct_specular = false;
    frame.environment_lighting = false;
    frame.visible_background = false;
    frame.transmission = false;
    frame.participating_media = false;
    return frame;
}

[[nodiscard]] constexpr bool uses_mesh_clusters(FrameOptions const& options) {
    return options.mesh_cluster_culling && options.output != Output::PathReference && options.output != Output::ShadowMap &&
           !options.software_primary() && (options.gpu_frustum_culling || options.gpu_occlusion_culling);
}

[[nodiscard]] constexpr bool uses_primary_visibility_pass(FrameOptions const& options) { return options.software_primary(); }

[[nodiscard]] constexpr bool resolves_map_visibility(FrameOptions const& options) {
    return options.visibility_buffer() && maps_shadows(options.technique) && !traces_shadows(options.technique);
}

inline constexpr std::array fsr_quality_labels{L"Off", L"Native AA", L"Quality", L"Balanced", L"Performance", L"Ultra performance"};

FrameOptions frame_options(scene::RenderSettings const& settings);
// Select the output before applying explicit per-view sampling overrides.
void select_frame_output(FrameOptions& frame, Output output);

[[nodiscard]] constexpr unsigned path_sample_limit(FrameOptions const& options) {
    return options.continuous_reference ? scene::RenderSettings::max_path_samples
                                        : std::clamp(options.reference_samples, 1U, scene::RenderSettings::max_path_samples);
}

struct UpscalingStatus {
    unsigned      requested_quality = 0;
    unsigned      effective_quality = 0;
    unsigned      render_width = 0, render_height = 0;
    unsigned      display_width = 0, display_height = 0;
    unsigned      jitter_phases = 0;
    std::uint64_t frames = 0, resets = 0;
    std::string   provider;
    std::string   unavailable_reason;
};

struct SceneUploadStats {
    unsigned    meshes_in_use = 0;
    unsigned    mesh_uploads = 0;
    unsigned    texture_uploads = 0;
    unsigned    material_bindings_generated = 0;
    std::size_t instance_bytes = 0;
    std::size_t culling_patch_bytes = 0;
    std::size_t gpu_deformed_bounds = 0;
    std::size_t transport_rows = 0;
    bool        ray_tlas_rebuilt = false;
    bool        ray_blas_uploaded = false;
    bool        ray_tlas_refitted = false;
    bool        ray_tlas_quality_rebuilt = false;
    unsigned    ray_blas_refits = 0;
    unsigned    ray_blas_builds = 0;
    unsigned    ray_blas_background = 0;
    unsigned    ray_blas_pending = 0;
    bool        ray_atlas_pending = false;
    bool        ray_atlas_background = false;
    unsigned    ray_gpu_meshes = 0;
    unsigned    ray_gpu_fallback_meshes = 0;
    unsigned    ray_gpu_refit_meshes = 0;
    unsigned    ray_gpu_dispatches = 0;
    std::size_t ray_gpu_topology_bytes = 0;
    std::size_t ray_gpu_scratch_bytes = 0;
    std::size_t ray_node_upload_bytes = 0;
    std::size_t ray_tlas_upload_bytes = 0;
    std::size_t ray_instance_upload_bytes = 0;
    std::size_t ray_surface_row_upload_bytes = 0;
    // Bound atlases may also contain meshes shared with another view.
    unsigned            ray_atlas_meshes = 0;
    unsigned            ray_atlas_single_leaves = 0;
    unsigned            ray_atlas_binary_fallbacks = 0;
    std::size_t         ray_atlas_node_bytes = 0;
    std::size_t         ray_atlas_triangle_bytes = 0;
    std::size_t         ray_blas_triangle_order_bytes = 0;
    std::size_t         ray_atlas_triangle_directory_bytes = 0;
    bool                ray_static_atlas_uploaded = false;
    bool                ray_deformed_atlas_uploaded = false;
    std::size_t         ray_deformed_triangles = 0;
    RayAtlasUpdateStats ray_atlas_update{};
    RayAtlasUpdateStats ray_pose_atlas_update{};
};

struct PassTimings {
    std::array<double, static_cast<unsigned>(Stage::Count)> milliseconds{};
    std::array<bool, static_cast<unsigned>(Stage::Count)>   available{};
    [[nodiscard]] double stage(Stage stage) const { return milliseconds[static_cast<unsigned>(stage)]; }
    [[nodiscard]] bool measured(Stage stage) const { return available[static_cast<unsigned>(stage)]; }
};

struct ShadowTechnique {
    wchar_t const* label;
    wchar_t const* file_stem;
    char const*    shader_file;
};

inline constexpr std::array techniques{
    ShadowTechnique{.label = L"Hard shadows", .file_stem = L"hard", .shader_file = "HardVisibility.dxil"},
    ShadowTechnique{.label = L"Filtered shadows", .file_stem = L"filtered", .shader_file = "FilteredVisibility.dxil"},
    ShadowTechnique{.label = L"Contact-hardening shadows", .file_stem = L"soft", .shader_file = "SoftVisibility.dxil"},
    ShadowTechnique{.label = L"Software ray-traced shadows", .file_stem = L"ray", .shader_file = "RayVisibility.dxil"},
    ShadowTechnique{.label = L"Shadows off", .file_stem = L"off", .shader_file = nullptr}};

struct PassOutput {
    wchar_t const* label;
    wchar_t const* file_stem;
    wchar_t const* name;
    unsigned       preview_mode;
    Stage          stage;
};

inline constexpr std::array outputs{
    PassOutput{.label = L"Light depth", .file_stem = L"shadow-map", .name = L"Shadow map", .preview_mode = 1, .stage = Stage::Shadow},
    PassOutput{.label = L"Direct-light visibility",
               .file_stem = L"visibility",
               .name = L"Visibility mask",
               .preview_mode = 1,
               .stage = Stage::Visibility},
    PassOutput{
        .label = L"Composited scene", .file_stem = L"lighting", .name = L"Final lighting", .preview_mode = 0, .stage = Stage::Lighting},
    PassOutput{.label = L"Ambient visibility",
               .file_stem = L"occlusion",
               .name = L"Ambient occlusion",
               .preview_mode = 1,
               .stage = Stage::Occlusion},
    PassOutput{
        .label = L"Logarithmic camera depth", .file_stem = L"depth", .name = L"Camera depth", .preview_mode = 2, .stage = Stage::Surface},
    PassOutput{.label = L"World-space surface normals",
               .file_stem = L"normals",
               .name = L"Surface normals",
               .preview_mode = 3,
               .stage = Stage::Surface},
    PassOutput{.label = L"Reflected radiance and hit confidence",
               .file_stem = L"reflections",
               .name = L"Scene reflections",
               .preview_mode = 4,
               .stage = Stage::Reflections},
    PassOutput{
        .label = L"Material base color", .file_stem = L"base-color", .name = L"Base color", .preview_mode = 5, .stage = Stage::Materials},
    PassOutput{
        .label = L"Material roughness", .file_stem = L"roughness", .name = L"Roughness", .preview_mode = 1, .stage = Stage::Materials},
    PassOutput{.label = L"Material metallic", .file_stem = L"metallic", .name = L"Metallic", .preview_mode = 1, .stage = Stage::Materials},
    PassOutput{.label = L"Material emission", .file_stem = L"emission", .name = L"Emission", .preview_mode = 0, .stage = Stage::Materials},
    PassOutput{.label = L"Diffuse lighting from world-space probes",
               .file_stem = L"probe-diffuse",
               .name = L"Probe diffuse",
               .preview_mode = 0,
               .stage = Stage::Probes},
    PassOutput{.label = L"Progressive scene-linear software reference",
               .file_stem = L"path-reference",
               .name = L"Path reference",
               .preview_mode = 0,
               .stage = Stage::Reference},
    PassOutput{.label = L"Current-to-previous surface motion",
               .file_stem = L"motion-vectors",
               .name = L"Motion vectors",
               .preview_mode = 6,
               .stage = Stage::Surface},
    PassOutput{.label = L"Stable raster surface entity IDs",
               .file_stem = L"surface-id",
               .name = L"Surface ID",
               .preview_mode = 7,
               .stage = Stage::Surface},
    PassOutput{.label = L"UV0", .file_stem = L"uv0", .name = L"UV0", .preview_mode = 8, .stage = Stage::Materials},
    PassOutput{
        .label = L"Vertex normal", .file_stem = L"vertex-normal", .name = L"Vertex normal", .preview_mode = 3, .stage = Stage::Materials},
    PassOutput{.label = L"Tangent", .file_stem = L"tangent", .name = L"Tangent", .preview_mode = 3, .stage = Stage::Materials},
    PassOutput{.label = L"Visibility row",
               .file_stem = L"visibility-row",
               .name = L"Visibility row",
               .preview_mode = 9,
               .stage = Stage::DepthPrepass},
    PassOutput{
        .label = L"Triangle ID", .file_stem = L"triangle-id", .name = L"Triangle ID", .preview_mode = 10, .stage = Stage::DepthPrepass},
    PassOutput{.label = L"Face orientation",
               .file_stem = L"face-orientation",
               .name = L"Face orientation",
               .preview_mode = 11,
               .stage = Stage::DepthPrepass},
    PassOutput{.label = L"Geometry page residency",
               .file_stem = L"page-residency",
               .name = L"Page residency",
               .preview_mode = 12,
               .stage = Stage::DepthPrepass},
    PassOutput{
        .label = L"Winning cluster", .file_stem = L"cluster-id", .name = L"Cluster ID", .preview_mode = 13, .stage = Stage::DepthPrepass},
    PassOutput{.label = L"Cluster hierarchy height",
               .file_stem = L"cluster-height",
               .name = L"Hierarchy height",
               .preview_mode = 14,
               .stage = Stage::DepthPrepass},
    PassOutput{
        .label = L"Linear depth", .file_stem = L"linear-depth", .name = L"Linear depth", .preview_mode = 15, .stage = Stage::Materials},
    PassOutput{.label = L"World position",
               .file_stem = L"world-position",
               .name = L"World position",
               .preview_mode = 16,
               .stage = Stage::Materials},
    PassOutput{.label = L"Geometric normal",
               .file_stem = L"geometric-normal",
               .name = L"Geometric normal",
               .preview_mode = 3,
               .stage = Stage::Materials},
    PassOutput{.label = L"Material source row",
               .file_stem = L"material-id",
               .name = L"Material source row",
               .preview_mode = 17,
               .stage = Stage::Materials},
    PassOutput{
        .label = L"Direct diffuse", .file_stem = L"direct-diffuse", .name = L"Direct diffuse", .preview_mode = 0, .stage = Stage::Lighting},
    PassOutput{.label = L"Direct specular",
               .file_stem = L"direct-specular",
               .name = L"Direct specular",
               .preview_mode = 0,
               .stage = Stage::Lighting},
    PassOutput{.label = L"Environment diffuse",
               .file_stem = L"environment-diffuse",
               .name = L"Environment diffuse",
               .preview_mode = 0,
               .stage = Stage::Lighting},
    PassOutput{.label = L"Environment specular",
               .file_stem = L"environment-specular",
               .name = L"Environment specular",
               .preview_mode = 0,
               .stage = Stage::Lighting},
    PassOutput{.label = L"Shadow visibility",
               .file_stem = L"shadow-visibility",
               .name = L"Shadow visibility",
               .preview_mode = 1,
               .stage = Stage::Lighting},
    PassOutput{.label = L"Indirect diffuse",
               .file_stem = L"indirect-diffuse",
               .name = L"Indirect diffuse",
               .preview_mode = 0,
               .stage = Stage::Lighting},
    PassOutput{.label = L"Indirect specular",
               .file_stem = L"indirect-specular",
               .name = L"Indirect specular",
               .preview_mode = 0,
               .stage = Stage::Lighting},
    PassOutput{.label = L"Invalid values",
               .file_stem = L"invalid-values",
               .name = L"Invalid values",
               .preview_mode = 20,
               .stage = Stage::Lighting},
    PassOutput{.label = L"Scene-linear luminance",
               .file_stem = L"scene-luminance",
               .name = L"Scene-linear luminance",
               .preview_mode = 21,
               .stage = Stage::Lighting},
    PassOutput{.label = L"Pre-exposure multiplier",
               .file_stem = L"pre-exposure",
               .name = L"Pre-exposure multiplier",
               .preview_mode = 22,
               .stage = Stage::Lighting},
    PassOutput{.label = L"Final HDR composition",
               .file_stem = L"final-hdr",
               .name = L"Final HDR composition",
               .preview_mode = 23,
               .stage = Stage::Lighting},
    PassOutput{.label = L"Primary hit distance",
               .file_stem = L"ray-hit-distance",
               .name = L"Primary hit distance",
               .preview_mode = 24,
               .stage = Stage::Surface},
    PassOutput{.label = L"Intersection provider",
               .file_stem = L"trace-type",
               .name = L"Intersection provider",
               .preview_mode = 25,
               .stage = Stage::Surface},
    PassOutput{.label = L"Triangle identity",
               .file_stem = L"triangle-identity",
               .name = L"Triangle identity",
               .preview_mode = 26,
               .stage = Stage::Materials},
    PassOutput{.label = L"Source correspondence",
               .file_stem = L"source-correspondence",
               .name = L"Source correspondence",
               .preview_mode = 27,
               .stage = Stage::DepthPrepass}};

inline constexpr std::array viewport_outputs{Output::Lighting,
                                             Output::Depth,
                                             Output::Normals,
                                             Output::ShadowMap,
                                             Output::Visibility,
                                             Output::Occlusion,
                                             Output::Reflections,
                                             Output::BaseColor,
                                             Output::Roughness,
                                             Output::Metallic,
                                             Output::Emission,
                                             Output::ProbeDiffuse,
                                             Output::PathReference,
                                             Output::MotionVectors,
                                             Output::SurfaceId,
                                             Output::Uv0,
                                             Output::VertexNormal,
                                             Output::Tangent,
                                             Output::VisibilityRow,
                                             Output::PrimitiveId,
                                             Output::FaceOrientation,
                                             Output::PageResidency,
                                             Output::ClusterId,
                                             Output::ClusterHeight,
                                             Output::LinearDepth,
                                             Output::WorldPosition,
                                             Output::GeometricNormal,
                                             Output::MaterialId,
                                             Output::DirectDiffuse,
                                             Output::DirectSpecular,
                                             Output::EnvironmentDiffuse,
                                             Output::EnvironmentSpecular,
                                             Output::ShadowVisibility,
                                             Output::IndirectDiffuse,
                                             Output::IndirectSpecular,
                                             Output::InvalidValues,
                                             Output::SceneLuminance,
                                             Output::PreExposure,
                                             Output::FinalHdr,
                                             Output::RayHitDistance,
                                             Output::TraceType,
                                             Output::TriangleIdentity,
                                             Output::SourceCorrespondence};
} // namespace tajs::renderer
