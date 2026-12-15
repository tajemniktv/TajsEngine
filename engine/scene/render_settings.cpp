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
        static constexpr std::array names{"raster"sv, "visibility_buffer"sv, "software_ray"sv};
        static constexpr std::array labels{"Raster"sv, "Visibility buffer"sv, "Software rays"sv};
        return {names, labels};
    } else if constexpr (std::is_same_v<T, DescriptorBinding>) {
        static constexpr std::array names{"automatic"sv, "bounded"sv};
        static constexpr std::array labels{"Automatic"sv, "Bounded descriptors"sv};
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
    } else if constexpr (std::is_same_v<T, ShadowMethod>) {
        static constexpr std::array labels{"Hard maps"sv, "Filtered maps"sv, "Contact-hardening maps"sv, "Software rays"sv,
                                           "Near rays → filtered maps"sv};
        return {std::span(shadow_method_names).first<static_cast<unsigned>(ShadowMethod::Off)>(), labels};
    } else if constexpr (std::is_same_v<T, AmbientOcclusionMethod>) {
        static constexpr std::array names{"screen_space"sv, "ray_traced"sv};
        static constexpr std::array labels{"Screen space"sv, "Software rays"sv};
        return {names, labels};
    } else if constexpr (std::is_same_v<T, SpecularIndirect>) {
        static constexpr std::array labels{"Environment"sv, "Screen space"sv, "Screen → software rays"sv, "Software rays"sv};
        return {std::span(specular_indirect_names).first<static_cast<unsigned>(SpecularIndirect::Off)>(), labels};
    } else if constexpr (std::is_same_v<T, DiffuseIndirect>) {
        static constexpr std::array labels{"Environment"sv, "Diffuse probes"sv, "Screen space"sv, "Screen → probes"sv};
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
    if (key == "static_mesh_lod_error_pixels")
        return "static_mesh_lod_enabled";
    if (key == "mesh_page_budget_kib")
        return "mesh_paging_enabled";
    if (key == "material_mip_upload_kib")
        return "mip_streaming_enabled";
    if (key == "ray_instance_rebuild_percent")
        return "ray_instance_rebuild_enabled";
    if (key == "path_phase_target_ms")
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
    field<&Settings::primary_visibility>("primary_visibility", "Primary visibility", "Selects how the first visible surface is found.",
                                         Group::Geometry),
    field<&Settings::gpu_frustum_culling>("gpu_frustum_culling", "GPU frustum culling", "Culls objects outside the camera frustum.",
                                          Group::Geometry),
    field<&Settings::gpu_occlusion_culling>("gpu_occlusion_culling", "GPU occlusion culling",
                                            "Rejects occluded camera draws against conservative current-frame depth.", Group::Geometry),
    field<&Settings::wave_culling>("wave_culling", "Wave operations for culling",
                                   "Use wave operations to compact visible objects and clusters. Unsupported GPUs use scalar operations.",
                                   Group::Implementation),
    field<&Settings::static_mesh_lod_enabled>("static_mesh_lod_enabled", "Static mesh LOD",
                                              "Choose simplified meshes by screen error. Path Reference uses full detail.",
                                              Group::Geometry),
    field<&Settings::static_mesh_lod_error_pixels>("static_mesh_lod_error_pixels", "Static mesh LOD error",
                                                   "Estimated screen error for simplified static meshes. Lower values keep more detail.",
                                                   Group::Geometry, "px", core::SettingRange{0.001, 64}),
    field<&Settings::terrain_cell_proxies>(
        "terrain_cell_proxies", "Distant terrain proxies",
        "Use spare cell memory to show coarse terrain beyond loaded regions. Excludes props and collision.", Group::Geometry),
    field<&Settings::mesh_cluster_culling>("mesh_cluster_culling", "Mesh cluster culling",
                                           "Cull triangle groups in static meshes with raster or visibility-buffer camera culling.",
                                           Group::Geometry),
    field<&Settings::mesh_paging_enabled>("mesh_paging_enabled", "Mesh detail paging",
                                          "Stream fine pages of large meshes within the selected geometry budget.", Group::Geometry),
    field<&Settings::mesh_page_budget_kib>("mesh_page_budget_kib", "Detail page budget",
                                           "Fine geometry for large static meshes. Uses the LOD error or 1 px.", Group::Geometry, "KiB",
                                           core::SettingRange{1, 1048576}),
    field<&Settings::mip_streaming_enabled>("mip_streaming_enabled", "Stream texture mips",
                                            "Upload finer base color levels progressively in raster views.", Group::Geometry),
    field<&Settings::material_mip_upload_kib>(
        "material_mip_upload_kib", "Base color mip uploads",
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
        "Use software rays near the camera and blend into filtered maps over the last 20% of the transition depth.", Group::Shadows),
    field<&Settings::directional_shadow_pages>(
        "directional_shadow_pages", "Directional detail pages",
        "Refine visible sun shadow receivers with a small page cache. Cascades supply missing or invalid coverage.", Group::Shadows),
    field<&Settings::shadow_update_budget>(
        "shadow_update_budget", "Shadow update limit",
        "Dirty map views per frame. Zero refreshes all. Required sun coverage and one pending local view can exceed the limit.",
        Group::Shadows, "views/frame", core::SettingRange{0, Settings::max_shadow_updates_per_frame}),
    field<&Settings::shadow_filter_scale>("shadow_filter_scale", "Filter scale",
                                          "Scales filtered, contact-hardening and depth-blended directional maps.", Group::Shadows, {},
                                          core::SettingRange{Settings::min_shadow_filter_scale, Settings::max_shadow_filter_scale}),
    field<&Settings::shadow_ray_distance_m>("shadow_ray_distance_m", "Ray transition depth",
                                            "Blends near software rays into filtered maps over the last 20% of this view depth.",
                                            Group::Shadows, "m",
                                            core::SettingRange{Settings::min_shadow_ray_distance_m, Settings::max_shadow_ray_distance_m}),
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
        "Screen hits replace covered probe directions. Missing probe coverage falls back to environment light when enabled.",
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
        "Screen confidence determines the covered share. Software rays can fill the remainder before environment fallback.",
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
    field<&Settings::path_sample_limit>("path_sample_limit", "Target samples per pixel",
                                        "Finite accumulation target. Continuous views ignore this target. Captures always use it.",
                                        Group::PathTransport, "SPP", core::SettingRange{1, Settings::max_path_samples}),
    field<&Settings::path_max_bounces>("path_max_bounces", "Maximum bounces",
                                       "Maximum BSDF or phase-scattering events along a path. Enter 1 to 64.", Group::PathTransport, {},
                                       core::SettingRange{1, Settings::max_path_bounces}),
    field<&Settings::path_samples_per_frame>(
        "path_samples_per_frame", "Samples per pixel per frame",
        "Target rate from 0.01 to 32. Large batches refine over several frames. Raster batches share one primary hit.",
        Group::PathTransport, "SPP/frame", core::SettingRange{Settings::min_path_samples_per_frame, Settings::max_path_samples_per_frame}),
    field<&Settings::path_adaptive_budget>(
        "path_adaptive_budget", "Adaptive path budget",
        "Adjust work per interactive phase using completed GPU timings. Reference and captures use fixed work.", Group::PathTransport),
    field<&Settings::path_phase_target_ms>("path_phase_target_ms", "Interactive phase target",
                                           "Target GPU time per interactive phase, clamped to at least 0.1 ms.", Group::PathTransport, "ms",
                                           core::SettingRange{0.1, 50}),
    field<&Settings::path_denoise>("path_denoise", "Denoising",
                                   "Filters the displayed path image while preserving raw accumulated radiance.", Group::PathTransport),
    field<&Settings::mesh_light_sampling>(
        "mesh_light_sampling", "Sample emissive meshes",
        "Mix direct samples of emitting triangles with reflected paths in vacuum. Uses the same bounce limit.", Group::PathTransport),
    field<&Settings::direct_light_sampling>(
        "direct_light_sampling", "Direct light sampling",
        "Reservoir samples eight analytic lights at the first hit. Reuse includes the previous sample's light. "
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
        "ray_build_method", "Mesh BVH builder",
        "Median balances triangle counts. Binned SAH estimates traversal cost. Morton groups nearby triangle centers by a spatial key.",
        Group::Implementation),
    field<&Settings::ray_traversal>(
        "ray_traversal", "Mesh BVH traversal",
        "Binary visits nearer nodes first. Stackless uses escape links. Wide groups four children. Compressed groups eight with conservative bounds and binary fallback.",
        Group::Implementation),
    field<&Settings::gpu_binary_bvh>(
        "gpu_binary_bvh", "Build BVH nodes on GPU",
        "Build and refit Binary or Compressed 8 mesh nodes on the GPU. Unsupported meshes retain a CPU fallback.", Group::Implementation),
    field<&Settings::async_software_blas>(
        "async_software_blas", "Build mesh BVHs in background",
        "Raster views can use fallback lighting during mesh builds and atlas packing. Primary rays, path lighting and captures wait for complete geometry.",
        Group::Implementation),
    field<&Settings::ray_geometry_mode>(
        "ray_geometry_mode", "Animated ray geometry",
        "Refit reuses the previous pose's hierarchy. Split keeps animated triangles in separate GPU buffers when extended descriptors are available.",
        Group::Implementation),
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
        "Keep intersection vertices and shading attributes in separate buffers. Requires extended bindings. Animated meshes in a separate atlas already use this layout.",
        Group::Implementation),
    field<&Settings::descriptor_binding>(
        "descriptor_binding", "Descriptor binding",
        "Automatic uses supported direct heap indexing; bounded forces the bounded shader and binding path.", Group::Implementation),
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

std::string render_setting_inactive_reason(RenderSettings const& s, std::string_view key) {
    auto const entry = std::ranges::find(schema, key, &RenderSettingDefinition::key);
    if (entry == schema.end()) {
        throw std::invalid_argument(std::format("Unknown render setting '{}'.", key));
    }
    bool const            path = s.lighting_transport == LightingTransport::Path;
    bool const            software = s.primary_visibility == PrimaryVisibility::SoftwareRay;
    bool const            camera_culling = !software && (s.gpu_frustum_culling || s.gpu_occlusion_culling);
    bool const            shadow_maps = s.has_direct_receiver() && s.shadows_enabled && s.shadow_method != ShadowMethod::RayTraced;
    bool const            shadow_culling = !path && shadow_maps && s.gpu_shadow_culling;
    bool const            probes = uses_diffuse_probes(s.requested_diffuse());
    bool const            probe_denied = probes && s.indirect_work == RenderQuality::Custom && !admits_probe_update(s.indirect_ray_budget);
    bool const            reflection_rays = traces_specular(s.requested_specular());
    bool const            rays = s.final_uses_rays();
    constexpr char const* composable = "Requires composable lighting.";
    if (!entry->enable_key.empty()) {
        auto const gate = std::ranges::find(schema, entry->enable_key, &RenderSettingDefinition::key);
        if (gate == schema.end() || gate->enable_key == key)
            throw std::logic_error("Invalid render setting dependency.");
        if (auto const reason = render_setting_inactive_reason(s, gate->key); !reason.empty())
            return reason;
        if (!std::get<bool>(gate->get(s)))
            return std::format("Enable {}.", gate->label);
    }
    // Path transport owns only enabled terms. A disabled term still reports its switch.
    if (path && (key == "shadow_method" || key == "specular_indirect" || key == "diffuse_indirect"))
        return "Path transport traces this contribution directly.";
    // Provider-specific controls share eligibility across basic and advanced groups.
    if (key.starts_with("probe_")) {
        if (path)
            return composable;
        if (!probes)
            return "Select diffuse probes.";
        if (probe_denied)
            return "The indirect ray budget cannot cover one probe update.";
        if (key == "probe_updates_per_frame" && s.indirect_work != RenderQuality::Custom)
            return "Set Indirect work to Custom to use this limit.";
        return "";
    }
    if (key.starts_with("ssil_"))
        return path ? composable : uses_screen_diffuse(s.requested_diffuse()) ? "" : "Select screen-space diffuse lighting.";
    switch (entry->group) {
        case Group::Quality:
            if (key == "geometry_detail" && !s.static_mesh_lod_enabled && !s.mesh_paging_enabled)
                return "Enable static mesh LOD or mesh paging.";
            if (path && key != "geometry_detail") {
                return composable;
            }
            if (key == "shadow_updates" && !shadow_maps) {
                return "Requires shadow maps.";
            }
            if (key == "indirect_ray_budget" && s.indirect_work != RenderQuality::Custom) {
                return "Set Indirect work to Custom to use this limit.";
            }
            if ((key == "indirect_work" || key == "indirect_ray_budget") && !probes && !reflection_rays) {
                return "Select probes or software reflection rays.";
            }
            break;
        case Group::Geometry:
            if (key == "mip_streaming_enabled" && rays) {
                return "Final uses software rays and requires full geometry and textures.";
            }
            if ((key == "static_mesh_lod_error_pixels" || key == "mesh_page_budget_kib") && s.geometry_detail != RenderQuality::Custom) {
                return "Set Geometry detail to Custom to use these limits.";
            }
            if (key == "terrain_cell_proxies" && path)
                return composable;
            if (software && (key == "gpu_frustum_culling" || key == "gpu_occlusion_culling" || key == "mesh_cluster_culling"))
                return "Requires raster or visibility buffer.";
            if (!camera_culling && key == "mesh_cluster_culling")
                return "Enable camera frustum or occlusion culling.";
            break;
        case Group::Shadows:
            // Indirect path vertices and volume events can still see analytic lights.
            if (path && key == "shadows_enabled")
                return "";
            if (!s.has_direct_receiver())
                return "Enable direct diffuse, direct specular or transmission.";
            if (key == "shadows_enabled" || key == "shadow_method")
                return "";
            if (path)
                return composable;
            if (key == "shadow_update_budget" && s.shadow_updates != RenderQuality::Custom) {
                return "Set Shadow updates to Custom to use this limit.";
            }
            if (key == "paged_local_shadows" && shadow_maps && (s.shadow_updates != RenderQuality::Custom || s.shadow_update_budget != 0)) {
                return "A shadow update limit requires local page caching.";
            }
            if (key == "shadow_ray_distance_m" && s.shadow_method != ShadowMethod::NearRaysFarMaps)
                return "Select near rays and far filtered maps.";
            if (key == "shadow_filter_scale" && s.shadow_method != ShadowMethod::Filtered &&
                s.shadow_method != ShadowMethod::ContactHardening && s.shadow_method != ShadowMethod::NearRaysFarMaps)
                return "Requires filtered, soft or depth-blended maps.";
            if ((key == "paged_local_shadows" || key == "gpu_shadow_culling" || key == "directional_shadow_pages" ||
                 key == "shadow_update_budget") &&
                !shadow_maps)
                return "Requires shadow maps.";
            break;
        case Group::Reflections:
            if (key == "specular_indirect_enabled" || key == "specular_indirect")
                return "";
            if (path)
                return composable;
            if (key == "reflection_range_m" && !uses_scene_reflections(s.specular_indirect))
                return "Select a scene reflection method.";
            break;
        case Group::AmbientOcclusion:
            if (path)
                return composable;
            if (!s.environment_lighting)
                return "Enable environment lighting.";
            if (s.requested_diffuse() != DiffuseIndirect::Environment && !(probe_denied && s.diffuse_indirect == DiffuseIndirect::Probes)) {
                return "Applies to environment diffuse, including probe fallback.";
            }
            break;
        case Group::GlobalIllumination:
        case Group::Lighting:
            break;
        case Group::PathTransport:
            if (!path)
                return "Requires path lighting.";
            if (key == "mesh_light_sampling" && s.path_max_bounces < 2)
                return "Requires at least two bounces.";
            if (key == "path_sample_limit" && s.path_continuous)
                return "Continuous mode ignores the target in live views.";
            break;
        case Group::Reconstruction:
        case Group::Presentation:
            if (path)
                return composable;
            if (key.starts_with("fsr_") && s.reconstruction_method != ReconstructionMethod::Fsr)
                return "Select FSR reconstruction.";
            break;
        case Group::Display:
            break;
        case Group::Implementation:
            if (key == "gpu_particle_instances") {
                return rays ? "Software rays require full particle geometry." : "";
            }
            if (key == "wave_culling") {
                return camera_culling || shadow_culling ? "" : "Enable GPU camera or shadow culling.";
            }
            if (key == "spectral_absorption") {
                if (!path)
                    return "Requires path lighting.";
                return s.participating_media ? "" : "Enable participating media.";
            }
            if (key != "descriptor_binding" && !rays)
                return "Select a software ray effect or path lighting.";
            if (key == "async_software_blas" && (path || software))
                return "Primary and path rays need complete geometry.";
            if (key == "gpu_binary_bvh" && !supports_gpu_build(s.ray_traversal)) {
                return "Select Binary or Compressed 8 traversal to build nodes on the GPU.";
            }
            if (key == "split_ray_triangles" && s.descriptor_binding == DescriptorBinding::Bounded)
                return "Select automatic descriptor binding.";
            break;
        case Group::Camera:
            break;
    }
    return {};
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
