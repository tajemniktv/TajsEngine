#include "engine/renderer/frame/frame_plan.h"
#include "engine/renderer/frame/frame_layout.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <stdexcept>
#include <string>

namespace tajs::renderer {
namespace {
using Product = FrameProduct;
using Provider = FrameProvider;

constexpr std::array products{
    FrameProductInfo{Product::RasterScene, "raster_scene"},
    FrameProductInfo{Product::RayScene, "ray_scene"},
    FrameProductInfo{Product::VisibleInstances, "visible_instances", "draw_counts"},
    FrameProductInfo{Product::DirectionalShadow, "directional_shadow"},
    FrameProductInfo{Product::LocalShadows, "local_shadows"},
    FrameProductInfo{Product::CameraDepth, "camera_depth"},
    FrameProductInfo{Product::SurfaceNormals, "surface_normals", "linear_capture"},
    FrameProductInfo{Product::GeometricNormals, "geometric_normals"},
    FrameProductInfo{Product::MotionVectors, "motion_vectors", "linear_capture"},
    FrameProductInfo{Product::SurfaceId, "surface_id", "picking"},
    FrameProductInfo{Product::Visibility, "visibility"},
    FrameProductInfo{Product::Occlusion, "occlusion"},
    FrameProductInfo{Product::ProbeAtlas, "probe_atlas"},
    FrameProductInfo{Product::ProbeDiffuse, "probe_diffuse", "linear_capture"},
    FrameProductInfo{Product::Lighting, "lighting"},
    FrameProductInfo{Product::Reflections, "reflections", "linear_capture"},
    FrameProductInfo{Product::MaterialPreview, "material_preview"},
    FrameProductInfo{Product::ReferenceRadiance, "reference_radiance", "linear_capture"},
    FrameProductInfo{Product::ReconstructedLighting, "reconstructed_lighting"},
    FrameProductInfo{Product::DisplayImage, "display_image", "display"},
    FrameProductInfo{Product::OpaqueRadiance, "opaque_radiance"},
    FrameProductInfo{Product::CompositedRadiance, "composited_radiance"},
    FrameProductInfo{Product::DenoisedRadiance, "denoised_radiance"},
    FrameProductInfo{Product::SurfaceMaterial, "surface_material"},
    FrameProductInfo{Product::PrimitiveVisibility, "primitive_visibility", "visibility_readback"},
    FrameProductInfo{Product::DepthPyramid, "depth_pyramid", "depth_prediction"},
    FrameProductInfo{Product::OcclusionVisibleInstances, "occlusion_visible_instances", "draw_counts"},
    FrameProductInfo{Product::UpscaledRadiance, "upscaled_radiance"},
    FrameProductInfo{Product::PresentationGuides, "presentation_guides", "frame_generation"},
    FrameProductInfo{Product::ScreenDiffuseInputs, "screen_diffuse_inputs"},
    FrameProductInfo{Product::ExposureState, "exposure_state"},
    FrameProductInfo{Product::ShadowDraws, "shadow_draws", "shadow_draw_counts"},
    FrameProductInfo{Product::SpecularResponse, "specular_response"},
    FrameProductInfo{Product::ReceiverLights, "receiver_lights", "light_readback"},
    FrameProductInfo{Product::Sky, "sky"},
    FrameProductInfo{Product::SkyRadiance, "sky_radiance"},
    FrameProductInfo{Product::OpaqueSurfaceId, "opaque_surface_id"},
    FrameProductInfo{Product::PreviousDepthPyramid, "previous_depth_pyramid"},
    FrameProductInfo{Product::PredictedDepth, "predicted_depth"},
    FrameProductInfo{Product::PresentationLayers, "presentation_layers", "frame_generation"},
    FrameProductInfo{Product::ReflectionSource, "reflection_source"},
    FrameProductInfo{Product::LocalShadowMask, "local_shadow_mask"},
    FrameProductInfo{Product::EvaluatedMaterial, "evaluated_material"},
};
static_assert([] {
    for (unsigned index = 0; index < products.size(); ++index)
        if (static_cast<std::uint64_t>(products[index].product) != (1ULL << index))
            return false;
    return true;
}());

FramePass& pass(FramePlan& plan, Stage stage) { return plan.passes[static_cast<unsigned>(stage)]; }

void schedule(FramePlan& plan, Stage const stage, Product const reads, Product const writes) {
    pass(plan, stage) = {.reads = reads, .writes = writes, .required = true, .execute = true};
}

// A retained version is valid only for its producer, with a current
// certificate from that producer's owner. A publication bit alone is not proof.
Product retained_product(Stage stage, FrameAvailability const& availability) {
    switch (stage) {
        case Stage::Shadow:
            return availability.directional_shadow_cached ? Product::DirectionalShadow : Product::None;
        case Stage::LocalShadows:
            return availability.local_shadows_cached ? Product::LocalShadows : Product::None;
        case Stage::Probes:
            return availability.probes_cached && availability.probe_grid_valid && availability.probe_atlas_supported ? Product::ProbeAtlas
                                                                                                                     : Product::None;
        case Stage::Atmosphere:
            return availability.atmosphere_cached && availability.procedural_sky ? Product::SkyRadiance : Product::None;
        case Stage::Reference:
            return availability.reference_cached ? Product::ReferenceRadiance : Product::None;
        default:
            return Product::None;
    }
}

void resolve_cache(FramePlan& plan, Stage const stage) {
    auto& entry = pass(plan, stage);
    if (!entry.required) {
        return;
    }
    bool const cached = retained_product(stage, plan.availability) == entry.writes;
    entry.execute = !cached;
    auto const published = static_cast<std::uint64_t>(plan.published);
    auto const bit = static_cast<std::uint64_t>(entry.writes);
    plan.published = static_cast<Product>(cached ? published | bit : published & ~bit);
}

void schedule_atmosphere(FramePlan& plan) {
    // A settled path may be the only reader. Revisit this after the owner
    // validates the accumulation against this frame's projection and scene.
    if (std::ranges::any_of(plan.passes, [](FramePass const& p) { return p.execute && includes(p.reads, Product::SkyRadiance); })) {
        schedule(plan, Stage::Atmosphere, Product::RasterScene, Product::SkyRadiance);
        resolve_cache(plan, Stage::Atmosphere);
    } else {
        pass(plan, Stage::Atmosphere) = {};
        plan.published =
            static_cast<Product>(static_cast<std::uint64_t>(plan.published) & ~static_cast<std::uint64_t>(Product::SkyRadiance));
    }
}

ProviderChoice unchanged(Provider const provider) { return {.requested = provider, .effective = provider}; }

ProviderChoice fallback(Provider const requested, Provider const effective = Provider::Unavailable) {
    return {.requested = requested, .effective = effective, .fallback = FrameFallback::RaySceneUnavailable};
}

Provider shadow_provider(Technique const technique) {
    switch (technique) {
        case Technique::Hard:
            return Provider::HardShadows;
        case Technique::Filtered:
            return Provider::FilteredShadows;
        case Technique::ContactHardening:
            return Provider::ContactHardeningShadows;
        case Technique::RayTraced:
            return Provider::RayTracedShadows;
        case Technique::Off:
            return Provider::UnoccludedLights;
    }
    return Provider::Unavailable;
}

struct FrameNeeds {
    bool lighting;
    bool visibility;
    bool occlusion;
    bool reflections;
    bool probes;
};

ProviderChoice choose_primary(FrameOptions const& request, FrameAvailability const& scene, bool paths, bool ray_ready) {
    auto const raster = Provider::HardwareRaster;
    auto const primary = request.software_primary() ? Provider::SoftwarePrimary : raster;
    // Camera paths through media need every oriented crossing. Points and lines
    // require the native coverage tail, which inline camera rays cannot read.
    if (paths && scene.has_medium_interfaces && scene.has_nontriangles)
        return {primary, Provider::Unavailable, FrameFallback::NonTriangleMediumTransport};
    if (paths && scene.has_medium_interfaces && !request.software_primary())
        return ray_ready ? ProviderChoice{primary, Provider::SoftwarePrimary, FrameFallback::MediumInterfacePrimary} : fallback(primary);
    if (paths && scene.has_nontriangles && request.software_primary())
        return {primary, raster, FrameFallback::NonTriangleRasterPrimary};
    if (request.software_primary() && !ray_ready)
        return fallback(primary, paths ? Provider::Unavailable : raster);
    return unchanged(primary);
}

void choose_providers(FramePlan& plan, FrameNeeds const& needs, FrameAvailability const& availability, bool ray_ready) {
    auto const requested = plan.effective;
    // The atlas layout is fixed before a frame is planned.
    plan.effective.ray_geometry_mode = availability.ray_geometry_mode;
    plan.effective.ray_build = availability.ray_build;
    plan.effective.ray_build.gpu_binary &= scene::supports_gpu_build(availability.ray_build.traversal);
    auto const constraint = reconstruction_constraint(plan.requested, availability.perspective_camera);
    plan.effective.temporal_antialiasing =
        requested.temporal_antialiasing && (constraint == FrameFallback::None || constraint == FrameFallback::OrthographicUpscaling);
    plan.effective.fsr_quality = 0U;
    if (plan.requested.fsr_quality) {
        auto const native = plan.effective.temporal_antialiasing ? Provider::TemporalLighting : Provider::SurfaceLighting;
        plan.reconstruction = {Provider::FsrUpscaling, Provider::Unavailable, constraint};
        if (constraint == FrameFallback::OrthographicUpscaling) {
            plan.reconstruction.effective = native;
        } else if (constraint == FrameFallback::None) {
            if (availability.fsr_available) {
                plan.effective.fsr_quality = requested.fsr_quality;
                plan.effective.temporal_antialiasing = false;
                plan.reconstruction.effective = Provider::FsrUpscaling;
            } else {
                plan.reconstruction = {Provider::FsrUpscaling, native, FrameFallback::UpscalerUnavailable};
            }
        }
    } else if (plan.requested.temporal_antialiasing) {
        plan.reconstruction = plan.effective.temporal_antialiasing
                                  ? unchanged(Provider::TemporalLighting)
                                  : ProviderChoice{Provider::TemporalLighting, Provider::Unavailable, constraint};
    }
    if (plan.requested.frame_generation) {
        plan.generation_fallback = constraint;
        if (constraint == FrameFallback::None && (!requested.presentation_supported || !availability.presentation_inputs)) {
            plan.generation_fallback = FrameFallback::PresentationUnavailable;
        }
    }
    plan.effective.frame_generation = requested.frame_generation && plan.generation_fallback == FrameFallback::None;
    if (requested.output != Output::ShadowMap) {
        plan.primary = choose_primary(requested, availability, plan.integrates_paths(), ray_ready);
    }
    plan.effective.primary_visibility =
        plan.primary.effective == Provider::SoftwarePrimary ? scene::PrimaryVisibility::SoftwareRay : scene::PrimaryVisibility::Raster;
    plan.effective.normal_comparison = plan.integrates_paths() || plan.primary.effective == Provider::Unavailable
                                           ? NormalComparison{}
                                           : plan.requested.comparison_for(plan.requested.output);
    using enum scene::SpecularIndirect;
    auto& specular = plan.effective.specular_indirect;
    specular = requested.specular_indirect == Off ? Off : Environment;
    bool const final_lighting = needs.lighting && requested.output == Output::Lighting;
    if (needs.reflections) {
        // A raw hits view is a tracer request, even with environment-only Final.
        specular = requested.has_reflections() ? requested.specular_indirect : ScreenSpace;
        plan.specular = unchanged(specular == RayTraced ? Provider::RayTracedReflections : Provider::ScreenSpaceReflections);
        if (final_lighting && !availability.specular_response_supported) {
            plan.specular.effective = Provider::EnvironmentSpecular;
            plan.specular.fallback = FrameFallback::SpecularResponseUnavailable;
            specular = Environment;
        } else if (specular == RayTraced && !ray_ready) {
            plan.specular =
                fallback(Provider::RayTracedReflections, final_lighting ? Provider::EnvironmentSpecular : Provider::Unavailable);
            specular = Environment;
        }
    } else if (final_lighting && !requested.diffuse_view()) {
        plan.specular = unchanged(specular == Off ? Provider::SpecularIndirectOff : Provider::EnvironmentSpecular);
    }
    plan.composite_reflections = final_lighting && plan.effective.has_reflections();
    // Screen diffuse is applied after tracing. Specular views consume the
    // uncomposited source and never read that gather or its receivers.
    bool const omit_gather = requested.specular_view() && requested.uses_screen_diffuse();
    bool const screen = needs.lighting && requested.output == Output::Lighting && requested.uses_screen_diffuse() && !omit_gather;
    if (needs.probes) {
        bool const enough_budget = scene::admits_probe_update(requested.indirect_ray_budget);
        plan.diffuse = unchanged(Provider::DiffuseProbes);
        if (!ray_ready || !availability.probe_grid_valid || !enough_budget || !availability.probe_atlas_supported) {
            plan.diffuse.effective = needs.lighting ? Provider::EnvironmentDiffuse : Provider::Unavailable;
            plan.diffuse.fallback = !enough_budget                   ? FrameFallback::InsufficientProbeBudget
                                    : !ray_ready                     ? FrameFallback::RaySceneUnavailable
                                    : !availability.probe_grid_valid ? FrameFallback::InvalidProbeGrid
                                                                     : FrameFallback::ProbeAtlasUnavailable;
        }
    } else if (screen) {
        plan.diffuse = unchanged(Provider::ScreenSpaceDiffuse);
        if (!availability.screen_diffuse_supported) {
            plan.diffuse.effective = Provider::EnvironmentDiffuse;
            plan.diffuse.fallback = FrameFallback::ScreenDiffuseUnavailable;
        }
    } else if (needs.lighting) {
        plan.diffuse = unchanged(requested.diffuse_indirect == scene::DiffuseIndirect::Off ? Provider::DiffuseIndirectOff
                                                                                           : Provider::EnvironmentDiffuse);
    }
    plan.uses_probes = plan.diffuse.effective == Provider::DiffuseProbes;
    // Only the untested environment lobe can consume a second visibility estimate.
    // Resolve the diffuse provider first, including its fallback from probes.
    plan.effective.ambient_occlusion = needs.lighting && !omit_gather && requested.environment_lighting && requested.ambient_occlusion &&
                                       (plan.diffuse.effective == Provider::EnvironmentDiffuse ||
                                        (specular == ScreenSpace && plan.diffuse.effective == Provider::DiffuseIndirectOff));
    if (needs.occlusion) {
        auto const estimator = requested.ray_ambient_occlusion ? Provider::RayTracedOcclusion : Provider::ScreenSpaceOcclusion;
        if (requested.output != Output::Occlusion && !plan.effective.ambient_occlusion) {
            plan.occlusion = {estimator, Provider::Unavailable, FrameFallback::IneligibleOcclusion};
        } else {
            plan.occlusion =
                requested.ray_ambient_occlusion && !ray_ready ? fallback(estimator, Provider::ScreenSpaceOcclusion) : unchanged(estimator);
        }
    }
    plan.effective.ray_ambient_occlusion = plan.occlusion.effective == Provider::RayTracedOcclusion;
    using Diffuse = scene::DiffuseIndirect;
    plan.effective.diffuse_indirect = plan.diffuse.effective == Provider::ScreenSpaceDiffuse ? Diffuse::ScreenSpace
                                      : plan.uses_probes                                     ? Diffuse::Probes
                                      : (plan.diffuse.effective == Provider::EnvironmentDiffuse ||
                                         (requested.output == Output::Reflections && requested.diffuse_indirect != Diffuse::Off))
                                          ? Diffuse::Environment
                                          : Diffuse::Off;
}

void describe_output(FramePlan& plan) {
    if (plan.integrates_paths()) {
        plan.output_product = plan.effective.reference_denoise ? Product::DenoisedRadiance : Product::ReferenceRadiance;
        plan.output_producer = plan.primary.effective == Provider::Unavailable
                                   ? ProviderChoice{Provider::PathIntegration, Provider::Unavailable, plan.primary.fallback}
                               : includes(plan.published, Product::RayScene) ? unchanged(Provider::PathIntegration)
                                                                             : fallback(Provider::PathIntegration);
        return;
    }
    switch (output_source(plan.requested.output)) {
        case Output::ShadowMap:
            plan.output_product = Product::DirectionalShadow;
            plan.output_producer = unchanged(Provider::ShadowDepth);
            break;
        case Output::Visibility:
            plan.output_product = Product::Visibility;
            plan.output_producer = plan.visibility;
            break;
        case Output::Lighting: {
            bool const temporal = plan.effective.temporal_antialiasing;
            plan.output_product = plan.effective.fsr_quality != 0U ? Product::UpscaledRadiance
                                  : temporal                       ? Product::ReconstructedLighting
                                  : plan.composite_radiance        ? Product::CompositedRadiance
                                                                   : Product::Lighting;
            // An indirect view consumes native lighting directly. Its disabled
            // upscaler is a reported constraint, not its output producer.
            plan.output_producer =
                plan.reconstruction.requested == Provider::FsrUpscaling && plan.requested.indirect_debug == IndirectDebug::None
                    ? plan.reconstruction
                    : unchanged(temporal ? Provider::TemporalLighting : Provider::SurfaceLighting);
            break;
        }
        case Output::Occlusion:
            plan.output_product = Product::Occlusion;
            plan.output_producer = plan.occlusion;
            break;
        case Output::Depth:
            plan.output_product = Product::CameraDepth;
            plan.output_producer = plan.primary;
            break;
        case Output::Normals:
            plan.output_product = Product::SurfaceNormals;
            plan.output_producer = plan.primary;
            break;
        case Output::Reflections:
            plan.output_product = Product::Reflections;
            plan.output_producer = plan.specular;
            break;
        case Output::TriangleIdentity:
            if (plan.availability.has_nontriangles) {
                plan.output_product = Product::MaterialPreview;
                plan.output_producer = {Provider::MaterialPreview, Provider::Unavailable, FrameFallback::TriangleMeshRequired};
                break;
            }
            [[fallthrough]];
        case Output::Uv0:
        case Output::VertexNormal:
        case Output::Tangent:
        case Output::LinearDepth:
        case Output::WorldPosition:
        case Output::GeometricNormal:
        case Output::MaterialId:
        case Output::BaseColor:
        case Output::Roughness:
        case Output::Metallic:
        case Output::Emission:
            plan.output_product = Product::MaterialPreview;
            plan.output_producer = unchanged(Provider::MaterialPreview);
            break;
        case Output::ProbeDiffuse:
            plan.output_product = Product::ProbeDiffuse;
            plan.output_producer = plan.diffuse;
            break;
        case Output::PathReference:
            throw std::logic_error("Path Reference requires path integration.");
        case Output::MotionVectors:
            plan.output_product = Product::MotionVectors;
            plan.output_producer = plan.primary;
            break;
        case Output::VisibilityRow:
        case Output::PrimitiveId:
        case Output::ClusterId:
        case Output::ClusterHeight:
        case Output::SourceCorrespondence:
        case Output::PageResidency:
        case Output::FaceOrientation:
            plan.output_product = Product::PrimitiveVisibility;
            plan.output_producer =
                plan.effective.visibility_buffer() && !plan.availability.has_nontriangles
                    ? unchanged(Provider::VisibilityBufferSurfaces)
                    : ProviderChoice{Provider::VisibilityBufferSurfaces, Provider::Unavailable, FrameFallback::TriangleVisibilityRequired};
            break;
        case Output::SurfaceId:
            plan.output_product = Product::SurfaceId;
            plan.output_producer = plan.primary;
            break;
        default:
            throw std::logic_error("Unresolved diagnostic output.");
    }
}

void schedule_shadows(FramePlan& plan, FrameAvailability const& availability, bool directional_map, bool local_maps) {
    if (directional_map) {
        schedule(plan, Stage::Shadow, Product::RasterScene, Product::DirectionalShadow);
        resolve_cache(plan, Stage::Shadow);
    }
    if (local_maps) {
        schedule(plan, Stage::LocalShadows, Product::RasterScene, Product::LocalShadows);
        resolve_cache(plan, Stage::LocalShadows);
    }
    plan.effective.gpu_shadow_culling = (plan.executes(Stage::Shadow) || plan.executes(Stage::LocalShadows)) &&
                                        plan.requested.gpu_shadow_culling && availability.has_instances &&
                                        availability.shadow_culling_supported;
    if (plan.effective.gpu_shadow_culling) {
        schedule(plan, Stage::ShadowCulling, Product::RasterScene, Product::ShadowDraws);
        for (auto stage : {Stage::Shadow, Stage::LocalShadows}) {
            if (plan.executes(stage))
                pass(plan, stage).reads = Product::RasterScene | Product::ShadowDraws;
        }
    }
}

// The retest rebuilds the draw list from all rows. It replaces the frustum
// list and, when prediction is enabled, owns the recovered camera coverage.
Product schedule_coverage(FramePlan& plan, bool depth_prepass) {
    bool const culling = plan.effective.gpu_frustum_culling;
    auto const frustum_geometry = Product::RasterScene | (culling ? Product::VisibleInstances : Product::None);
    bool const prediction = plan.effective.depth_prediction != DepthPrediction::Off;
    auto const coverage = Product::CameraDepth |
                          (plan.effective.visibility_buffer() && !plan.effective.depth_only ? Product::PrimitiveVisibility : Product::None);
    bool const ordered = plan.effective.depth_prediction == DepthPrediction::OrderedPrefix;
    bool const history = prediction && !ordered;
    if (history)
        plan.published = plan.published | Product::PreviousDepthPyramid;
    if (culling) {
        schedule(plan, Stage::Culling, Product::RasterScene | (history ? Product::PreviousDepthPyramid : Product::None),
                 Product::VisibleInstances);
    }
    if (depth_prepass) {
        schedule(plan, Stage::DepthPrepass, frustum_geometry, prediction ? Product::PredictedDepth : coverage);
    }
    if (plan.effective.gpu_occlusion_culling) {
        schedule(plan, Stage::DepthPyramid, prediction ? Product::PredictedDepth : Product::CameraDepth, Product::DepthPyramid);
        schedule(plan, Stage::OcclusionCulling,
                 Product::RasterScene | Product::DepthPyramid | (ordered ? Product::PredictedDepth : Product::None),
                 Product::OcclusionVisibleInstances | (prediction ? coverage : Product::None));
    }
    return plan.effective.gpu_occlusion_culling ? Product::RasterScene | Product::OcclusionVisibleInstances : frustum_geometry;
}

void schedule_lighting(FramePlan& plan, FrameAvailability const& availability, Product geometry, bool scene_lighting, bool local_maps) {
    if (plan.uses_probes) {
        schedule(plan, Stage::Probes, Product::RasterScene | Product::RayScene, Product::ProbeAtlas);
        resolve_cache(plan, Stage::Probes);
    }
    if (plan.requested.output == Output::ProbeDiffuse) {
        schedule(plan, Stage::Lighting, geometry | Product::CameraDepth | Product::ProbeAtlas, Product::ProbeDiffuse);
        return;
    }
    if (!scene_lighting) {
        return;
    }

    auto receivers = geometry | Product::CameraDepth;
    // Camera-depth lists and blocker masks cannot represent a recessed receiver.
    bool const connected = plan.effective.normal_comparison.relief == ReliefMode::Connected;
    if (!connected && plan.analytic_lighting_enabled() && plan.requested.light_selection == AnalyticLightSelection::ReceiverClusters &&
        plan.effective.visibility_buffer() && availability.receiver_lists_supported && !availability.has_nontriangles &&
        !availability.has_view_layers && plan.requested.output == Output::Lighting) {
        plan.effective.light_selection = AnalyticLightSelection::ReceiverClusters;
        schedule(plan, Stage::ReceiverLights, Product::CameraDepth | Product::GeometricNormals | Product::RasterScene,
                 Product::ReceiverLights);
        receivers = receivers | Product::ReceiverLights;
    }
    if (local_maps) {
        receivers = receivers | Product::LocalShadows;
    }
    auto inputs = receivers;
    if (plan.executes(Stage::Visibility))
        inputs = inputs | Product::Visibility;
    if (plan.effective.ambient_occlusion) {
        inputs = inputs | Product::Occlusion;
    }
    if (plan.uses_probes) {
        inputs = inputs | Product::ProbeAtlas;
    }
    plan.trace_local_shadows = traces_shadows(plan.effective.technique) && plan.analytic_lighting_enabled() &&
                               availability.has_local_shadow_lights && availability.ray_scene == RaySceneStatus::Populated;
    // The mask belongs to the opaque receiver at camera depth. Ordered view
    // layers still trace their own connections at their own surface positions.
    if (!connected && plan.trace_local_shadows && availability.local_shadow_mask_supported && !plan.effective.software_primary() &&
        !plan.effective.shadow_receiver && !availability.has_nontriangles) {
        schedule(plan, Stage::LocalShadowMask, receivers | Product::RayScene, Product::LocalShadowMask);
        inputs = inputs | Product::LocalShadowMask;
    } else if (plan.trace_local_shadows || plan.connected_sun_shadows()) {
        inputs = inputs | Product::RayScene;
    }
    auto const diffuse = plan.effective.uses_screen_diffuse() || plan.effective.diffuse_view();
    if (plan.effective.visible_background) {
        schedule(plan, Stage::Sky, Product::RasterScene, Product::Sky);
        inputs = inputs | Product::Sky;
    }
    // Resolve the winning triangle once. Split lighting reads the evaluated
    // BSDF and receiver geometry instead of decoding the primitive again.
    plan.compact_material = plan.effective.normal_comparison.relief == ReliefMode::Current &&
                            plan.effective.normal_comparison.filter != NormalFilter::Shaded &&
                            plan.effective.indirect_debug < IndirectDebug::DirectDiffuse && !availability.needs_extended_material &&
                            plan.effective.visibility_buffer() && !availability.has_nontriangles &&
                            plan.requested.output == Output::Lighting && !plan.requested.shadow_receiver && !plan.inline_local_shadows() &&
                            frame_layout::receiver_outputs(plan.effective) == 0U && !plan.effective.secondary.active();
    if (plan.compact_material && plan.requested.split_material_resolve && availability.split_material_supported) {
        plan.effective.split_material_resolve = true;
        schedule(plan, Stage::MaterialResolve, Product::RasterScene | Product::PrimitiveVisibility | Product::CameraDepth,
                 Product::EvaluatedMaterial);
        inputs = static_cast<Product>(static_cast<std::uint64_t>(inputs) & ~static_cast<std::uint64_t>(Product::PrimitiveVisibility));
        inputs = inputs | Product::EvaluatedMaterial;
    }
    // Local map comparisons can consult an already-linked source. Even
    // split lighting then needs the winning triangle ID, but no vertex decode.
    if (local_maps && plan.can_project_receivers())
        inputs = inputs | Product::PrimitiveVisibility | Product::RayScene;
    schedule(plan, Stage::Lighting, inputs,
             (plan.effective.separate_reflection_source() ? Product::ReflectionSource : Product::None) | Product::Lighting |
                 (diffuse ? Product::ScreenDiffuseInputs : Product::None) |
                 (plan.effective.needs_specular_response() ? Product::SpecularResponse : Product::None));
}

void project_sampling(FrameOptions& frame, scene::RenderSettings const& settings, bool reference) {
    frame.light_selection = reference ? AnalyticLightSelection::None : settings.light_selection;
    frame.split_material_resolve = !reference && settings.split_material_resolve;
    frame.reproject_light_proposals = !reference && settings.reproject_light_proposals;
    frame.secondary = !reference && settings.secondary_hits
                          ? SecondaryHitOptions{settings.secondary_entries, settings.secondary_measure, settings.secondary_reduce_normals}
                          : SecondaryHitOptions{};
    frame.reference_samples = reference ? settings.reference_sample_limit : settings.path_sample_limit;
    frame.reference_bounces = reference ? settings.reference_max_bounces : settings.path_max_bounces;
    frame.reference_samples_per_frame =
        reference ? static_cast<float>(settings.reference_samples_per_frame) : settings.path_samples_per_frame;
    frame.path_roulette_start = reference ? settings.reference_roulette_start : settings.path_roulette_start;
    frame.path_roulette_min = reference ? settings.reference_roulette_min : settings.path_roulette_min;
    frame.path_roulette_max = reference ? settings.reference_roulette_max : settings.path_roulette_max;
    frame.path_uniform_tlas = reference ? settings.reference_uniform_tlas : settings.path_uniform_tlas;
    frame.path_seed = reference ? settings.reference_seed : settings.path_seed;
    frame.continuous_reference = reference ? settings.reference_continuous : settings.path_continuous;
    frame.mesh_light_sampling = reference ? settings.reference_mesh_light_sampling : settings.mesh_light_sampling;
    frame.path_wavefront = reference ? settings.reference_wavefront : settings.path_wavefront;
    frame.path_restart_at_target = !reference && settings.path_restart_at_target;
    frame.reference_denoise = !reference && settings.path_denoise;
    frame.path_width = reference ? 0U : settings.path_width;
    frame.path_height = reference ? 0U : settings.path_height;
    frame.path_scale = reference ? 1.F : settings.path_scale;
}
} // namespace

FrameOptions frame_options(scene::RenderSettings const& settings) {
    bool const   fsr = settings.reconstruction_enabled && settings.reconstruction_method == scene::ReconstructionMethod::Fsr;
    FrameOptions frame{.technique = settings.requested_shadows(),
                       .ambient_occlusion = settings.ao_enabled,
                       .ray_ambient_occlusion = settings.ao_method == scene::AmbientOcclusionMethod::RayTraced,
                       .specular_indirect = settings.requested_specular(),
                       .temporal_antialiasing =
                           settings.reconstruction_enabled && (settings.reconstruction_method == scene::ReconstructionMethod::TemporalAA ||
                                                               settings.fsr_fallback == scene::FsrFallback::TemporalAA),
                       .exposure_ev = settings.exposure_ev,
                       .eye_adaptation = settings.eye_adaptation,
                       .light_half_life_s = settings.light_half_life_s,
                       .dark_half_life_s = settings.dark_half_life_s,
                       .low_light_desaturation = settings.low_light_desaturation,
                       .ao_radius = settings.ao_radius,
                       .ao_intensity = settings.ao_intensity,
                       .reflection_range = settings.reflection_range,
                       .shadow_filter_scale = settings.shadow_filter_scale,
                       .paged_local_shadows = settings.paged_local_shadows,
                       .gpu_frustum_culling = settings.gpu_frustum_culling,
                       .gpu_occlusion_culling = settings.gpu_occlusion_culling,
                       .depth_prediction = settings.gpu_occlusion_culling && settings.gpu_frustum_culling &&
                                                   settings.primary_visibility == scene::PrimaryVisibility::Raster &&
                                                   settings.lighting_transport == scene::LightingTransport::Composable
                                               ? settings.depth_prediction
                                               : DepthPrediction::Off,
                       .gpu_shadow_culling = settings.gpu_shadow_culling,
                       .wave_culling = settings.wave_culling,
                       .static_mesh_lod_error_pixels =
                           (settings.gpu_geometry || settings.static_mesh_lod_enabled) ? settings.static_mesh_lod_error_pixels : 0,
                       .path_mesh_error_m = settings.path_fixed_lod ? settings.path_mesh_error_m : 0.F,
                       .terrain_cell_proxies = settings.terrain_cell_proxies,
                       .mesh_cluster_culling = settings.gpu_geometry || settings.mesh_cluster_culling,
                       .gpu_geometry = settings.gpu_geometry,
                       .mesh_page_budget_kib = (settings.gpu_geometry || settings.mesh_paging_enabled) ? settings.mesh_page_budget_kib : 0,
                       .material_mip_upload_kib = settings.mip_streaming_enabled ? settings.material_mip_upload_kib : 0,
                       .material_gpu_budget_mib = settings.material_gpu_budget_mib,
                       .material_cpu_budget_mib = settings.material_cpu_budget_mib,
                       .primary_visibility = settings.primary_visibility,
                       .spectral_absorption = settings.spectral_absorption,
                       .direct_light_sampling = settings.direct_light_sampling,
                       .diffuse_indirect = settings.requested_diffuse(),
                       .ssil_radius = settings.ssil_radius,
                       .ssil_strength = settings.ssil_strength,
                       .probe_spacing = settings.probe_spacing,
                       .probe_radius = settings.probe_radius,
                       .probe_strength = settings.probe_strength,
                       .path_transport = settings.lighting_transport == scene::LightingTransport::Path,
                       .probe_updates_per_frame = settings.probe_updates_per_frame,
                       .fsr_quality = fsr ? static_cast<unsigned>(settings.fsr_quality) : 0U,
                       .fsr_sharpness = fsr && settings.fsr_sharpening_enabled ? settings.fsr_sharpness : 0,
                       .frame_generation = settings.frame_generation,
                       .ray_geometry_mode = settings.ray_geometry_mode,
                       .ray_build = settings.ray_build(),
                       .geometry_detail = settings.geometry_detail,
                       .shadow_updates = settings.shadow_updates,
                       .indirect_work = settings.indirect_work,
                       .shadow_update_budget = settings.shadow_update_budget,
                       .directional_shadow_pages = settings.directional_shadow_pages,
                       .indirect_ray_budget = settings.indirect_ray_budget,
                       .surface_emission = settings.surface_emission,
                       .direct_diffuse = settings.direct_diffuse,
                       .direct_specular = settings.direct_specular,
                       .environment_lighting = settings.environment_lighting,
                       .visible_background = settings.visible_background,
                       .transmission = settings.transmission,
                       .participating_media = settings.participating_media,
                       .intent = settings};
    project_sampling(frame, settings, false);
    return frame;
}

void select_frame_output(FrameOptions& frame, Output output) {
    bool const reference = output == Output::PathReference;
    bool const changed = reference != (frame.output == Output::PathReference);
    frame.output = output;
    if (!changed || !frame.intent)
        return;

    auto const& settings = *frame.intent;
    project_sampling(frame, settings, reference);
}

FrameFallback reconstruction_constraint(FrameOptions const& requested, bool perspective) {
    if (requested.output != Output::Lighting || requested.indirect_debug != IndirectDebug::None) {
        return FrameFallback::NativeOutput;
    }
    if (frame_uses_path_transport(requested)) {
        return FrameFallback::PathUpscaling;
    }
    return perspective ? FrameFallback::None : FrameFallback::OrthographicUpscaling;
}

unsigned path_extent(unsigned output, unsigned base, float scale) {
    if (!output)
        return 0;
    float const factor = std::isfinite(scale) ? std::clamp(scale, .01F, 1.F) : 1.F;
    return std::clamp(static_cast<unsigned>(std::round(static_cast<float>(base ? std::min(base, 16384U) : output) * factor)), 1U, output);
}

bool frame_uses_path_transport(FrameOptions const& requested) {
    return requested.output == Output::PathReference || (requested.output == Output::Lighting && requested.path_transport);
}

FrameOptions resolve_work_limits(FrameOptions requested) {
    if (contribution_output(requested.output))
        requested.indirect_debug = contribution_mode(requested.output);
    if (radiance_output(requested.output))
        requested.eye_adaptation = false;
    requested.output = output_source(requested.output);
    // Isolate a single opaque receiver product through the regular BSDF.
    // Environment views measure the standalone IBL response before replacement
    // by screen or world estimators. Preserve the selected shadow method.
    auto const diagnostic = requested.indirect_debug;
    if (requested.output == Output::Lighting && diagnostic >= IndirectDebug::DirectDiffuse &&
        diagnostic <= IndirectDebug::ShadowVisibility) {
        bool const visibility = diagnostic == IndirectDebug::ShadowVisibility;
        bool const diffuse = diagnostic == IndirectDebug::EnvironmentDiffuse;
        bool const specular = diagnostic == IndirectDebug::EnvironmentSpecular;
        requested.path_transport = false;
        requested.direct_diffuse = visibility || diagnostic == IndirectDebug::DirectDiffuse;
        requested.direct_specular = visibility || diagnostic == IndirectDebug::DirectSpecular;
        requested.environment_lighting = diffuse || specular;
        requested.diffuse_indirect = diffuse ? scene::DiffuseIndirect::Environment : scene::DiffuseIndirect::Off;
        requested.specular_indirect = specular ? scene::SpecularIndirect::Environment : scene::SpecularIndirect::Off;
        requested.ambient_occlusion = false;
        requested.visible_background = false;
        requested.surface_emission = false;
        requested.transmission = false;
        requested.participating_media = false;
        requested.eye_adaptation = false;
        requested.temporal_antialiasing = false;
        requested.fsr_quality = 0;
        requested.frame_generation = false;
    }
    // Custom fields remain authored independently. Presets never mutate the project.
    struct Limits {
        float    mesh_error_pixels;
        unsigned page_kib, shadow_views, probes, ray_limit;
    };
    constexpr std::array limits{Limits{0.F, 0, 0, 0, 0}, // Custom
                                Limits{4.F, 8192, 2, 16, 512U * 1024U}, Limits{2.F, 32768, 8, 64, 1024U * 1024U},
                                Limits{1.F, 131072, 24, 256, 4096U * 1024U}};
    if (requested.geometry_detail != scene::RenderQuality::Custom) {
        auto const& detail = limits.at(static_cast<unsigned>(requested.geometry_detail));
        if (requested.static_mesh_lod_error_pixels > 0)
            requested.static_mesh_lod_error_pixels = detail.mesh_error_pixels;
        if (requested.mesh_page_budget_kib)
            requested.mesh_page_budget_kib = detail.page_kib;
    }
    if (requested.shadow_updates != scene::RenderQuality::Custom) {
        requested.shadow_update_budget = limits.at(static_cast<unsigned>(requested.shadow_updates)).shadow_views;
    }
    if (requested.indirect_work != scene::RenderQuality::Custom) {
        auto const& indirect = limits.at(static_cast<unsigned>(requested.indirect_work));
        requested.probe_updates_per_frame = indirect.probes;
        requested.indirect_ray_budget = indirect.ray_limit;
    }
    if (requested.output != Output::Lighting || requested.path_transport) {
        requested.indirect_ray_budget = 0;
    }
    if (requested.output != Output::Lighting || !requested.path_transport)
        requested.path_mesh_error_m = 0;
    if (requested.output == Output::PathReference || requested.path_mesh_error_m > 0) {
        requested.static_mesh_lod_error_pixels = 0;
        requested.mesh_page_budget_kib = 0;
    }
    if (requested.gpu_geometry && !(requested.mesh_page_budget_kib && uses_mesh_clusters(requested) && requested.gpu_frustum_culling &&
                                    requested.visibility_buffer() && !requested.path_transport)) {
        // A rejected GPU request cannot silently activate the CPU comparison cuts.
        requested.gpu_geometry = false;
        requested.mesh_page_budget_kib = 0;
        requested.static_mesh_lod_error_pixels = 0;
    }
    requested.shadow_update_budget = std::min(requested.shadow_update_budget, scene::RenderSettings::max_shadow_updates_per_frame);
    requested.probe_updates_per_frame =
        std::clamp(requested.probe_updates_per_frame, 1U, scene::RenderSettings::max_probe_updates_per_frame);
    return requested;
}

namespace {
FramePlan plan_passes(FrameOptions requested, FrameAvailability const& published) {
    auto      availability = published;
    FramePlan plan{};
    plan.capabilities = published;
    plan.availability = availability;
    plan.requested = requested;
    requested = resolve_work_limits(requested);
    if (requested.output == Output::PathReference) {
        // A view-local reference selection preserves authored settings while using
        // independent camera rays and unfiltered accumulated radiance.
        requested.indirect_debug = IndirectDebug::None;
        requested.shadow_receiver.reset();
        requested.paged_local_shadows = false;
        requested.gpu_frustum_culling = false;
        requested.gpu_occlusion_culling = false;
        requested.depth_prediction = DepthPrediction::Off;
        requested.mesh_cluster_culling = false;
        if (requested.direct_light_sampling != scene::DirectLightSampling::Exhaustive)
            plan.direct_sampling_fallback = FrameFallback::ReferenceSampling;
        requested.direct_light_sampling = scene::DirectLightSampling::Exhaustive;
        requested.technique = Technique::Hard;
        requested.specular_indirect = scene::SpecularIndirect::Environment;
        requested.diffuse_indirect = scene::DiffuseIndirect::Environment;
        requested.surface_emission = true;
        requested.direct_diffuse = true;
        requested.direct_specular = true;
        requested.environment_lighting = true;
        requested.visible_background = true;
        requested.transmission = true;
        requested.participating_media = true;
        requested.primary_visibility = scene::PrimaryVisibility::SoftwareRay;
        requested.path_transport = true;
        requested.reference_denoise = false;
        requested.temporal_antialiasing = false;
        requested.fsr_quality = 0U;
        requested.frame_generation = false;
    }
    if (requested.output == Output::Emission || requested.output == Output::Reflections)
        requested.surface_emission = true;
    // A raw screen trace reads the lighting target directly. There is
    // no simultaneous camera composition to mask its source.
    if (requested.output == Output::Reflections && requested.specular_indirect != scene::SpecularIndirect::RayTraced) {
        requested.direct_diffuse = requested.direct_specular = requested.transmission = true;
        if (requested.diffuse_indirect == scene::DiffuseIndirect::Off)
            requested.diffuse_indirect = scene::DiffuseIndirect::Environment;
    }
    availability.has_medium_interfaces &= requested.participating_media;
    plan.effective = requested;
    auto const terms = transport_terms(requested);
    plan.transport = frame_uses_path_transport(requested) ? TransportPlan{.paths = terms} : TransportPlan{.surface = terms};
    plan.effective.path_transport = plan.integrates_paths();
    plan.effective.reference_denoise = plan.integrates_paths() && requested.reference_denoise;
    plan.effective.terrain_cell_proxies = requested.terrain_cell_proxies && !plan.integrates_paths();
    plan.effective.spectral_absorption = plan.integrates_paths() && requested.participating_media && requested.spectral_absorption;
    plan.effective.direct_light_sampling =
        plan.integrates_paths() ? requested.direct_light_sampling : scene::DirectLightSampling::Exhaustive;
    if (!plan.integrates_paths() || requested.output == Output::PathReference) {
        plan.effective.path_width = plan.effective.path_height = 0;
        plan.effective.path_scale = 1.F;
    }
    plan.effective.path_restart_at_target = plan.integrates_paths() &&
                                            (requested.output != Output::PathReference || requested.path_pixel) &&
                                            !requested.continuous_reference && requested.path_restart_at_target;
    if (plan.integrates_paths()) {
        using Limits = scene::RenderSettings;
        plan.effective.path_seed = std::min(requested.path_seed, Limits::max_path_seed);
        auto& effective = plan.effective;
        effective.path_roulette_start = std::min(requested.path_roulette_start, Limits::max_path_bounces);
        effective.path_roulette_min = std::min(requested.path_roulette_min, 100U);
        effective.path_roulette_max = std::clamp(requested.path_roulette_max, std::max(1U, effective.path_roulette_min), 100U);
        effective.reference_samples = std::clamp(requested.reference_samples, 1U, Limits::max_path_samples);
        effective.reference_bounces = std::clamp(requested.reference_bounces, 1U, Limits::max_path_bounces);
        auto const rate = std::isfinite(requested.reference_samples_per_frame) ? requested.reference_samples_per_frame : 1.F;
        effective.reference_samples_per_frame = std::clamp(std::floor(rate), 1.F, float(Limits::max_path_samples_per_frame));
    }
    plan.complex_path_transport =
        plan.integrates_paths() && (availability.has_medium_interfaces || availability.has_complex_path_transport);
    plan.thin_path_transport = plan.integrates_paths() && !plan.complex_path_transport && availability.has_thin_path_transport;
    // Mesh proposals need a reflected continuation. A transmission or volume
    // event can reach another eligible receiver only with a third path vertex.
    bool const primary_reflection =
        requested.diffuse_indirect != scene::DiffuseIndirect::Off || requested.specular_indirect != scene::SpecularIndirect::Off;
    bool const later_receiver =
        plan.effective.reference_bounces >= 3U && ((requested.transmission && (plan.complex_path_transport || plan.thin_path_transport)) ||
                                                   (requested.participating_media && plan.complex_path_transport));
    plan.effective.mesh_light_sampling = plan.integrates_paths() && requested.mesh_light_sampling &&
                                         plan.effective.reference_bounces >= 2U && (primary_reflection || later_receiver);
    plan.effective.light_selection = AnalyticLightSelection::None;
    plan.effective.split_material_resolve = false;
    plan.effective.secondary = {};
    bool const all_hits = plan.integrates_paths() && requested.output == Output::Lighting && !plan.complex_path_transport &&
                          !plan.thin_path_transport && !availability.has_nontriangles;
    if (plan.effective.direct_light_sampling == scene::DirectLightSampling::SpatialReservoir) {
        if (all_hits) {
            plan.effective.light_selection = AnalyticLightSelection::WorldAllHits;
        } else {
            plan.effective.direct_light_sampling = scene::DirectLightSampling::Exhaustive;
            plan.direct_sampling_fallback = FrameFallback::SpatialLightsUnsupported;
        }
    } else if (all_hits && requested.direct_light_sampling == scene::DirectLightSampling::Exhaustive &&
               (requested.light_selection == AnalyticLightSelection::UniformAllHits ||
                requested.light_selection == AnalyticLightSelection::WorldAllHits)) {
        plan.effective.light_selection = requested.light_selection;
    }
    plan.published = Product::RasterScene;
    bool const ray_ready = availability.ray_scene != RaySceneStatus::Unavailable;
    if (ray_ready) {
        plan.published = plan.published | Product::RayScene;
    }

    auto const output = requested.output;
    bool const surface = plan.transport.surface != 0U;
    bool const raw_hits = output == Output::Reflections;
    bool const screen_source = raw_hits && requested.specular_indirect != scene::SpecularIndirect::RayTraced;
    bool const lighting = surface || screen_source;
    FrameNeeds needs{
        .lighting = lighting,
        .visibility = false,
        // Preserve the request for diagnostics even when path transport owns visibility.
        .occlusion = output == Output::Occlusion || ((output == Output::Lighting || screen_source) && requested.ambient_occlusion),
        .reflections = raw_hits || (surface && requested.has_reflections() && !requested.diffuse_view()),
        .probes = output == Output::ProbeDiffuse || (lighting && requested.uses_probes()),
    };
    choose_providers(plan, needs, availability, ray_ready);
    // Only admitted screen readers can keep analytic visibility alive.
    needs.visibility = output == Output::Visibility || (lighting && plan.analytic_lighting_enabled() &&
                                                        (availability.has_shadow_casting_sun || availability.has_local_shadow_lights));
    if (lighting && !needs.visibility) {
        if (plan.analytic_lighting_enabled())
            plan.visibility = {shadow_provider(requested.technique), Provider::UnoccludedLights};
        plan.effective.technique = Technique::Off;
    }
    if (needs.visibility) {
        if (requested.output == Output::Visibility && !availability.has_shadow_casting_sun) {
            // The directional diagnostic still exports a unit visibility image.
            plan.effective.technique = Technique::Off;
            plan.visibility = {shadow_provider(requested.technique), Provider::UnoccludedLights};
        } else if (traces_shadows(requested.technique) && !ray_ready) {
            plan.effective.technique = Technique::Hard;
            if (!plan.effective.supports_relief(plan.effective.normal_comparison.relief))
                plan.effective.normal_comparison.relief = ReliefMode::Current;
            plan.visibility = fallback(shadow_provider(requested.technique), shadow_provider(plan.effective.technique));
        } else {
            plan.visibility = unchanged(shadow_provider(requested.technique));
        }
    }

    // Reservoir reuse can feed a winner into the next sample in the same batch.
    // Only independent samples may run concurrently in the compact queues.
    plan.effective.path_wavefront = plan.integrates_paths() && requested.path_wavefront && !plan.complex_path_transport &&
                                    !plan.thin_path_transport &&
                                    plan.effective.ray_build.traversal == scene::RayTraversalMethod::Compressed8 &&
                                    plan.effective.direct_light_sampling != scene::DirectLightSampling::ReservoirReuse &&
                                    plan.effective.light_selection == AnalyticLightSelection::None;
    plan.effective.reproject_light_proposals =
        requested.reproject_light_proposals && plan.path_uses_surface() && plan.analytic_lighting_enabled() &&
        requested.output == Output::Lighting && !plan.complex_path_transport && !plan.thin_path_transport &&
        !availability.has_nontriangles && plan.effective.direct_light_sampling == scene::DirectLightSampling::ReservoirReuse;
    if (plan.integrates_paths()) {
        // Enabled path visibility always tests a software ray. Composable map
        // choices remain in the request, never in the integrator's work.
        if (plan.effective.technique != Technique::Off)
            plan.effective.technique = Technique::RayTraced;
        // Paths own continuation sampling. Only lobe eligibility crosses this boundary.
        plan.effective.diffuse_indirect =
            requested.diffuse_indirect == scene::DiffuseIndirect::Off ? scene::DiffuseIndirect::Off : scene::DiffuseIndirect::Environment;
    }
    bool const reflection_rays = scene::traces_specular(plan.effective.specular_indirect);
    if (!plan.uses_probes && !reflection_rays) {
        plan.effective.indirect_ray_budget = 0;
    }
    plan.effective.probe_updates_per_frame =
        plan.uses_probes ? probe_allowance(requested.probe_updates_per_frame, plan.effective.indirect_ray_budget, reflection_rays) : 0U;
    if (output != Output::ShadowMap && (!needs.visibility || !maps_shadows(plan.effective.technique))) {
        plan.effective.shadow_update_budget = 0;
    }
    plan.effective.directional_shadow_pages = requested.directional_shadow_pages && needs.visibility &&
                                              maps_shadows(plan.effective.technique) && availability.directional_pages_supported;
    plan.effective.paged_local_shadows |= plan.effective.shadow_update_budget != 0;
    plan.composite_radiance = plan.transport.surface != 0U &&
                              (plan.composite_reflections || plan.effective.uses_screen_diffuse() || plan.effective.temporal_antialiasing ||
                               plan.effective.fsr_quality != 0U || plan.effective.frame_generation || availability.has_view_layers);

    describe_output(plan);
    // Admission follows the resolved primary. A software request may need
    // raster coverage after ray admission or for point and line primaries.
    if (plan.primary.effective == Provider::HardwareRaster && plan.available() &&
        plan.effective.needs_triangle_decode(availability.has_nontriangles) &&
        (!availability.visibility_addressable || !availability.visibility_fits_budget)) {
        plan.output_producer.effective = Provider::Unavailable;
        plan.output_producer.fallback =
            availability.visibility_addressable ? FrameFallback::VisibilityBudget : FrameFallback::VisibilityAddressLimit;
    }
    if (availability.ray_build_pending && !ray_ready) {
        for (auto* choice : {&plan.output_producer, &plan.primary, &plan.visibility, &plan.diffuse, &plan.occlusion, &plan.specular}) {
            if (choice->fallback == FrameFallback::RaySceneUnavailable) {
                choice->fallback = FrameFallback::RayBuildPending;
            }
        }
    }
    if (needs.visibility && plan.visibility.effective == Provider::Unavailable) {
        plan.output_producer.effective = Provider::Unavailable;
    }
    plan.effective.eye_adaptation = plan.available() && output == Output::Lighting && requested.eye_adaptation;
    if (requested.indirect_debug >= IndirectDebug::DirectDiffuse && requested.indirect_debug <= IndirectDebug::ShadowVisibility) {
        bool const missing_light = requested.indirect_debug == IndirectDebug::ShadowVisibility &&
                                   (requested.debug_light >= 1024U || requested.debug_light >= availability.light_slots.value_or(1024U));
        bool const supported = plan.available() && needs.lighting && output == Output::Lighting && !missing_light;
        plan.composite_radiance = false;
        plan.output_product = Product::Lighting;
        plan.output_producer =
            supported ? unchanged(Provider::IndirectDiagnostic)
                      : ProviderChoice{Provider::IndirectDiagnostic, Provider::Unavailable,
                                       missing_light ? FrameFallback::LightSlotUnavailable : FrameFallback::IndirectViewUnavailable};
    } else if (requested.indirect_debug != IndirectDebug::None) {
        bool const specular = requested.specular_view();
        bool const supported =
            plan.available() && needs.lighting && output == Output::Lighting &&
            (specular ? availability.specular_response_supported && plan.effective.specular_indirect != scene::SpecularIndirect::Off
                      : availability.screen_diffuse_supported && plan.effective.diffuse_indirect != scene::DiffuseIndirect::Off);
        plan.effective.eye_adaptation = false;
        plan.composite_radiance = supported;
        plan.output_product = Product::CompositedRadiance;
        plan.output_producer =
            supported ? unchanged(Provider::IndirectDiagnostic)
                      : ProviderChoice{Provider::IndirectDiagnostic, Provider::Unavailable, FrameFallback::IndirectViewUnavailable};
        if (!supported) {
            plan.effective.indirect_debug = IndirectDebug::None;
        }
    }
    plan.effective.wave_culling = false;
    plan.effective.depth_prediction = DepthPrediction::Off;
    plan.effective.gpu_shadow_culling = false;
    plan.effective.mesh_cluster_culling =
        plan.available() && availability.has_instances && uses_mesh_clusters(requested) && uses_mesh_clusters(plan.effective);
    if (!plan.available()) {
        plan.uses_probes = false;
        plan.effective.probe_updates_per_frame = 0U;
        plan.effective.gpu_frustum_culling = false;
        plan.effective.gpu_occlusion_culling = false;
        plan.effective.frame_generation = false;
        schedule(plan, Stage::Preview, Product::None, Product::DisplayImage);
        return plan;
    }

    bool const integrating = plan.integrates_paths();
    bool const surfaces = (!integrating || plan.path_uses_surface() || requested.reference_denoise) && output != Output::ShadowMap;
    plan.shared_surfaces = surfaces && (plan.effective.software_primary() || plan.path_uses_surface());
    plan.effective.gpu_occlusion_culling = surfaces && !plan.effective.software_primary() && availability.has_instances &&
                                           requested.gpu_occlusion_culling && plan.consumes_occlusion_results();
    bool const depth_prepass = surfaces && plan.effective.visibility_buffer();
    plan.effective.gpu_occlusion_culling &= availability.depth_pyramid_supported;
    plan.effective.mesh_cluster_culling &= uses_mesh_clusters(plan.effective);
    bool const culling = surfaces && !plan.effective.software_primary() && availability.has_instances && requested.gpu_frustum_culling;
    plan.effective.gpu_frustum_culling = culling;
    if (culling && !integrating && plan.effective.gpu_occlusion_culling && plan.effective.visibility_buffer()) {
        plan.effective.depth_prediction = requested.depth_prediction;
    } else if (requested.depth_prediction != DepthPrediction::Off) {
        plan.depth_prediction_fallback = FrameFallback::DepthPredictionUnsupported;
    }
    bool const raster_visibility = needs.visibility && maps_shadows(plan.effective.technique);
    bool const ray_visibility = needs.visibility && traces_shadows(plan.effective.technique);
    bool const directional_map = output == Output::ShadowMap || (raster_visibility && availability.has_shadow_casting_sun);
    bool const local_maps = needs.lighting && raster_visibility && availability.has_local_shadow_views;
    schedule_shadows(plan, availability, directional_map, local_maps);
    plan.effective.wave_culling = requested.wave_culling && availability.wave_operations &&
                                  (culling || plan.effective.gpu_occlusion_culling || plan.effective.gpu_shadow_culling);
    plan.effective.depth_only = plan.effective.isolated_depth(availability.has_nontriangles);
    auto const geometry = schedule_coverage(plan, depth_prepass);
    bool const layers = plan.composite_radiance && availability.has_view_layers && plan.effective.indirect_debug == IndirectDebug::None;
    auto const primary_ids = layers ? Product::OpaqueSurfaceId : Product::SurfaceId;
    if (surfaces) {
        // A prepassed surface reads depth, including the native point/line tail.
        // Predicted coverage is provisional until the current-depth retest.
        auto inputs = plan.effective.software_primary() ? Product::RayScene | Product::RasterScene : geometry;
        if (plan.effective.visibility_buffer())
            inputs = (availability.has_nontriangles ? geometry : Product::RasterScene) | Product::PrimitiveVisibility;
        schedule(plan, Stage::Surface, inputs | (depth_prepass ? Product::CameraDepth : Product::None),
                 (depth_prepass ? Product::None : Product::CameraDepth) | Product::SurfaceNormals | Product::GeometricNormals |
                     Product::MotionVectors | primary_ids | (plan.shared_surfaces ? Product::SurfaceMaterial : Product::None));
    }
    if (output == Output::Visibility ||
        (needs.visibility && availability.has_shadow_casting_sun && plan.effective.technique != Technique::Off)) {
        auto source = ray_visibility && availability.has_shadow_casting_sun ? Product::RayScene | Product::GeometricNormals : Product::None;
        if (source != Product::None && plan.effective.visibility_buffer())
            source = source | Product::PrimitiveVisibility | Product::RasterScene;
        if (directional_map) {
            auto receivers = geometry;
            if (uses_primary_visibility_pass(plan.effective))
                receivers = Product::GeometricNormals | Product::SurfaceNormals;
            else if (resolves_map_visibility(plan.effective)) {
                receivers = Product::PrimitiveVisibility | (availability.has_nontriangles ? geometry : Product::RasterScene);
                if (plan.can_project_receivers())
                    receivers = receivers | Product::RayScene;
            }
            source = source | Product::DirectionalShadow | receivers;
        }
        schedule(plan, Stage::Visibility, source == Product::None ? source : source | Product::CameraDepth, Product::Visibility);
    }
    if (plan.effective.ambient_occlusion || output == Output::Occlusion) {
        auto const source = plan.effective.ray_ambient_occlusion ? Product::RayScene | Product::GeometricNormals : Product::SurfaceNormals;
        schedule(plan, Stage::Occlusion, source | Product::CameraDepth, Product::Occlusion);
    }
    auto const shared_interaction = Product::SurfaceMaterial | Product::GeometricNormals | Product::SurfaceNormals;
    auto const lighting_geometry = plan.effective.software_primary()
                                       ? shared_interaction | Product::RayScene
                                       : Product::PrimitiveVisibility | (availability.has_nontriangles ? geometry : Product::RasterScene);
    bool const reflections = needs.reflections && plan.effective.has_reflections();
    if (!integrating && availability.secondary_supported && !availability.ray_counters && !requested.shadow_receiver &&
        requested.secondary.active() && (plan.uses_probes || (reflections && scene::traces_specular(plan.effective.specular_indirect)))) {
        auto& study = plan.effective.secondary;
        study = requested.secondary;
        study.reduce_normals &= plan.uses_probes;
        // Never mix approximate and exact lighting entries in one table.
        study.entries = study.reduce_normals ? 0U : std::bit_floor(std::min(65536U, study.entries));
    }
    schedule_lighting(plan, availability, lighting_geometry, needs.lighting, local_maps);
    if (reflections) {
        auto inputs = Product::CameraDepth | Product::SurfaceNormals | Product::GeometricNormals;
        if (plan.effective.specular_indirect != scene::SpecularIndirect::RayTraced) {
            inputs = inputs | (plan.effective.separate_reflection_source() ? Product::ReflectionSource : Product::Lighting);
        }
        if (scene::traces_specular(plan.effective.specular_indirect)) {
            inputs = inputs | Product::RayScene;
        }
        schedule(plan, Stage::Reflections, inputs, Product::Reflections);
    }
    if (plan.output_product == Product::MaterialPreview) {
        schedule(plan, Stage::Materials, lighting_geometry | Product::CameraDepth, Product::MaterialPreview);
    }
    if (integrating) {
        schedule(plan, Stage::Reference,
                 Product::RayScene | Product::RasterScene |
                     (plan.path_uses_surface() ? shared_interaction | Product::CameraDepth : Product::None),
                 Product::ReferenceRadiance);
        resolve_cache(plan, Stage::Reference);
        if (requested.reference_denoise) {
            schedule(plan, Stage::Denoise,
                     Product::ReferenceRadiance | Product::CameraDepth | Product::SurfaceNormals | Product::SurfaceId |
                         Product::SurfaceMaterial,
                     Product::DenoisedRadiance);
        }
    }
    if (plan.composite_radiance) {
        auto inputs = Product::Lighting | (plan.composite_reflections ? Product::Reflections : Product::None);
        if (plan.effective.needs_specular_response()) {
            inputs = inputs | Product::SpecularResponse | Product::CameraDepth | Product::SurfaceNormals | Product::GeometricNormals;
        }
        if (includes(plan.pass(Stage::Lighting).writes, Product::ScreenDiffuseInputs)) {
            if (plan.uses_probes) {
                inputs = inputs | Product::ProbeAtlas;
            }
            inputs = inputs | Product::ScreenDiffuseInputs | Product::CameraDepth | Product::SurfaceNormals | Product::GeometricNormals;
        }
        // The opaque image seeds the layer target by copy. Only the ordered
        // layer pass publishes final radiance and the corresponding picking IDs.
        schedule(plan, Stage::Composition, inputs, layers ? Product::OpaqueRadiance : Product::CompositedRadiance);
        if (layers) {
            auto layer_inputs = Product::OpaqueRadiance | Product::OpaqueSurfaceId | Product::CameraDepth | Product::RasterScene;
            if (directional_map) {
                layer_inputs = layer_inputs | Product::DirectionalShadow;
            }
            if (ray_visibility) {
                layer_inputs = layer_inputs | Product::RayScene;
            }
            if (local_maps) {
                layer_inputs = layer_inputs | Product::LocalShadows;
            }
            if (plan.uses_probes) {
                layer_inputs = layer_inputs | Product::ProbeAtlas;
            }
            schedule(plan, Stage::ViewLayers, layer_inputs, Product::CompositedRadiance | Product::SurfaceId);
        }
    }
    if (plan.effective.temporal_antialiasing) {
        schedule(plan, Stage::Reconstruction,
                 Product::CompositedRadiance | Product::CameraDepth | Product::MotionVectors | Product::SurfaceId,
                 Product::ReconstructedLighting);
    }
    if (plan.effective.fsr_quality != 0U) {
        schedule(plan, Stage::Upscaling, Product::CompositedRadiance | Product::CameraDepth | Product::MotionVectors,
                 Product::UpscaledRadiance | (plan.effective.frame_generation ? Product::PresentationGuides : Product::None));
    } else if (plan.effective.frame_generation) {
        schedule(plan, Stage::PresentationInputs, Product::CompositedRadiance | Product::CameraDepth | Product::MotionVectors,
                 Product::PresentationGuides);
    }
    if (availability.procedural_sky) {
        using enum Stage;
        auto const& frame = plan.effective;
        bool const  illumination = frame.environment_lighting && (frame.diffuse_indirect != scene::DiffuseIndirect::Off ||
                                                                  frame.specular_indirect != scene::SpecularIndirect::Off ||
                                                                  frame.transmission || frame.participating_media);
        for (auto consumer : {Probes, Sky, Lighting, Reflections, Reference, Composition, ViewLayers}) {
            auto&      input_pass = pass(plan, consumer);
            bool const background = (consumer == Sky || consumer == Reference) && plan.effective.visible_background;
            if (!input_pass.required || (!background && !illumination) ||
                (consumer == Composition && !frame.needs_specular_response() && !frame.uses_screen_diffuse() && !frame.diffuse_view()) ||
                (consumer == Reflections && !scene::traces_specular(frame.specular_indirect)))
                continue;
            input_pass.reads = input_pass.reads | Product::SkyRadiance;
        }
        schedule_atmosphere(plan);
    }
    auto preview_inputs = plan.output_product;
    if (output == Output::PageResidency || output == Output::SourceCorrespondence || cluster_output(output))
        preview_inputs = preview_inputs | Product::RasterScene;
    if (plan.effective.eye_adaptation) {
        schedule(plan, Stage::EyeAdaptation, plan.output_product, Product::ExposureState);
        preview_inputs = preview_inputs | Product::ExposureState;
    }
    schedule(plan, Stage::Preview, preview_inputs,
             Product::DisplayImage | (plan.effective.frame_generation ? Product::PresentationLayers : Product::None));
    // Visibility identities already contain the winning source row. Only
    // materialize additional guides for actual downstream readers. A mixed
    // topology draw shares the point and line targets.
    if (surfaces && plan.effective.visibility_buffer() && !plan.shared_surfaces && !availability.has_nontriangles) {
        Product demand = requested.capture_guides ? Product::SurfaceNormals | Product::MotionVectors : Product::None;
        for (auto const& consumer : plan.passes)
            demand = demand | consumer.reads;
        auto& guides = pass(plan, Stage::Surface);
        guides.writes = static_cast<Product>(static_cast<std::uint64_t>(guides.writes) & static_cast<std::uint64_t>(demand));
        if (guides.writes == Product::None)
            guides = {};
    }
    return plan;
}

FrameAvailability publication_inputs(FrameOptions const& request, bool has_back_transmission) {
    return {.ray_scene = RaySceneStatus::Populated,
            .has_instances = true,
            .has_local_shadow_views = true,
            .fsr_available = true,
            .presentation_inputs = true,
            .ray_geometry_mode = request.ray_geometry_mode,
            .ray_build = request.ray_build,
            .wave_operations = true,
            .interactive_materials = true,
            .has_back_transmission = has_back_transmission};
}

// A visibility segment reads the pinned coverage binding. Only the raster
// receiver shades a material. Unknown ray consumers must retain full chains
// until their off-screen reads have a demand and sampling policy.
bool ray_needs_full_material(Stage stage, bool software_primary) {
    switch (stage) {
        case Stage::Visibility:
        case Stage::LocalShadowMask:
        case Stage::Occlusion:
        case Stage::ViewLayers:
            return false;
        case Stage::Lighting:
            return software_primary;
        default:
            return true;
    }
}

FramePublication publication_for(FramePlan const& plan) {
    auto const& request = plan.requested;
    // Include reusable products. The next update must still have its inputs.
    std::array<bool, static_cast<unsigned>(Stage::Count)> readers{};
    std::optional<Stage>                                  full_material_reader;
    for (size_t i = 0; i < readers.size(); ++i) {
        readers[i] = plan.passes[i].required && includes(plan.passes[i].reads, Product::RayScene);
        auto const stage = static_cast<Stage>(i);
        if (readers[i] && !full_material_reader && ray_needs_full_material(stage, plan.effective.software_primary())) {
            full_material_reader = stage;
        }
    }
    bool const rays = std::ranges::contains(readers, true);
    bool const interactive = request.output == Output::Lighting && request.indirect_debug == IndirectDebug::None;
    return {.ray_scene = rays,
            .defer_rays = rays && interactive && request.ray_build.asynchronous && !request.software_primary() && !plan.integrates_paths(),
            .terrain_cell_proxies = plan.effective.terrain_cell_proxies,
            .mip_upload_kib = interactive && !full_material_reader ? request.material_mip_upload_kib : 0U,
            .full_material_reader = full_material_reader,
            .ray_readers = readers,
            .directional_casters = plan.pass(Stage::Shadow).required,
            .local_casters = plan.pass(Stage::LocalShadows).required};
}
} // namespace

FramePublication frame_publication(FrameOptions const& request, bool has_back_transmission, bool has_shadow_lights) {
    auto inputs = publication_inputs(request, has_back_transmission);
    inputs.has_shadow_casting_sun = inputs.has_local_shadow_lights = has_shadow_lights;
    return publication_for(plan_passes(request, inputs));
}

ProjectRenderPlan::ProjectRenderPlan(scene::RenderSettings const& settings) {
    auto const request = frame_options(settings);
    final = make_frame_plan(request, publication_inputs(request, true));
    publication = publication_for(final);
}

FramePlan make_frame_plan(FrameOptions request, FrameAvailability const& availability) {
    if (!request.ray_ao_sample_mask || request.ray_ao_sample_mask > 0xfffU)
        throw std::invalid_argument("Ray AO requires a nonempty twelve-bit sample mask.");
    auto plan = plan_passes(request, availability);
    // Reuse the resolved graph whenever admission has not removed a possible
    // consumer. For a degraded view, recover publication intent before fallback.
    bool const complete = plan.available() && availability.ray_scene != RaySceneStatus::Unavailable && availability.probe_grid_valid &&
                          availability.probe_atlas_supported && availability.screen_diffuse_supported &&
                          availability.specular_response_supported;
    bool const changed_layout = request.ray_build.traversal != plan.effective.ray_build.traversal;
    bool const report_layout = changed_layout || (request.ray_build.gpu_binary && !plan.effective.ray_build.gpu_binary);
    bool const needs_publication = plan.effective.gpu_geometry || report_layout || plan.effective.ray_build.asynchronous ||
                                   (availability.interactive_materials && request.material_mip_upload_kib);
    plan.effective.material_gpu_budget_mib = 0;
    plan.effective.material_cpu_budget_mib = 0;
    plan.effective.material_mip_upload_kib = 0;
    if (!needs_publication) {
        return plan;
    }
    auto const publication = complete ? publication_for(plan)
                                      : frame_publication(request, availability.has_back_transmission,
                                                          availability.has_shadow_casting_sun || availability.has_local_shadow_lights);
    if (plan.effective.gpu_geometry &&
        !(publication.permits_camera_cut() && plan.effective.mesh_cluster_culling && plan.effective.visibility_buffer())) {
        plan.effective.gpu_geometry = false;
        plan.effective.mesh_page_budget_kib = 0;
        plan.effective.static_mesh_lod_error_pixels = 0;
    }
    plan.effective.ray_build.asynchronous &= publication.defer_rays;
    if (availability.interactive_materials) {
        plan.full_material_reader = publication.full_material_reader;
        plan.effective.material_gpu_budget_mib = publication.mip_upload_kib ? request.material_gpu_budget_mib : 0U;
        plan.effective.material_cpu_budget_mib = publication.mip_upload_kib ? request.material_cpu_budget_mib : 0U;
        plan.effective.material_mip_upload_kib = publication.mip_upload_kib;
    }
    if (publication.ray_scene) {
        if (changed_layout) {
            plan.ray_layout_fallback = FrameFallback::PublishedRayLayout;
        }
        if (request.ray_build.gpu_binary && !plan.effective.ray_build.gpu_binary) {
            plan.ray_builder_fallback =
                !scene::supports_gpu_build(plan.effective.ray_build.traversal) ? FrameFallback::UnsupportedGpuLayout
                : availability.ray_scene == RaySceneStatus::Unavailable
                    ? (availability.ray_build_pending ? FrameFallback::RayBuildPending : FrameFallback::RaySceneUnavailable)
                : availability.ray_scene == RaySceneStatus::Empty ? FrameFallback::None
                                                                  : FrameFallback::CpuNodeBuild;
        }
    }
    return plan;
}

unsigned FramePlan::guide_mask() const {
    auto const writes = pass(Stage::Surface).writes;
    return (includes(writes, Product::SurfaceNormals) ? 1U : 0U) | (includes(writes, Product::GeometricNormals) ? 2U : 0U) |
           (includes(writes, Product::MotionVectors) ? 4U : 0U) |
           (includes(writes, Product::SurfaceId) || includes(writes, Product::OpaqueSurfaceId) ? 8U : 0U);
}

std::span<FrameProductInfo const> frame_products() { return products; }

FrameProduct FramePlan::checked_writes() const {
    if (available()) {
        auto const& integration = pass(Stage::Reference);
        if (transport.support(transport_terms(effective)) != TransportSupport::Supported || integrates_paths() != integration.required ||
            integrates_paths() != effective.path_transport || (transport.surface && !pass(Stage::Lighting).required))
            throw std::logic_error("Transport requires one supported owner per enabled contribution.");
        if ((compact_material && availability.needs_extended_material) || (effective.split_material_resolve && !compact_material) ||
            effective.split_material_resolve != pass(Stage::MaterialResolve).required ||
            effective.split_material_resolve != includes(pass(Stage::Lighting).reads, Product::EvaluatedMaterial))
            throw std::logic_error("A split material resolve requires a matching lighting consumer.");
        if (integrates_paths()) {
            if (path_uses_surface() != includes(integration.reads, Product::SurfaceMaterial))
                throw std::logic_error("Path input does not match the primary visibility provider.");
            for (auto stage :
                 {Stage::MaterialResolve, Stage::Lighting, Stage::Visibility, Stage::Shadow, Stage::LocalShadows, Stage::LocalShadowMask,
                  Stage::Occlusion, Stage::Probes, Stage::Reflections, Stage::Composition, Stage::ViewLayers})
                if (pass(stage).required)
                    throw std::logic_error("Full path integration already owns this lighting work.");
        }
        if (requested.output == Output::PathReference &&
            (!integrates_paths() || output_product != Product::ReferenceRadiance || effective.contribution_mask() ||
             effective.direct_light_sampling != scene::DirectLightSampling::Exhaustive ||
             effective.light_selection != AnalyticLightSelection::None || effective.secondary.active() ||
             effective.reproject_light_proposals || effective.fsr_quality || effective.frame_generation || effective.reference_denoise ||
             effective.temporal_antialiasing || effective.eye_adaptation || effective.indirect_debug != IndirectDebug::None ||
             effective.shadow_receiver || pass(Stage::Denoise).required || pass(Stage::Reconstruction).required ||
             pass(Stage::Upscaling).required))
            throw std::logic_error("Path Reference requires complete, native, unfiltered progressive radiance.");
    }
    // The target allocator needs this union anyway. Check the final recording
    // order here, after cache hits, recovery and phase scheduling are known.
    constexpr auto known = static_cast<Product>((1ULL << products.size()) - 1ULL);
    constexpr auto external = Product::RasterScene | Product::RayScene | Product::PreviousDepthPyramid;
    if (includes(published, Product::RayScene) && availability.ray_scene == RaySceneStatus::Unavailable)
        throw std::logic_error("The published ray scene is unavailable.");
    auto ready = published;
    auto declared = external;
    auto writes = Product::None;
    for (unsigned index = 0; index < passes.size(); ++index) {
        auto const& entry = passes[index];
        auto const  error = [index](char const* reason) { return std::logic_error(std::string(stages[index].key) + " - " + reason); };
        if (!entry.required) {
            if (entry.execute || entry.reads != Product::None || entry.writes != Product::None)
                throw error("Inactive frame stage declares work.");
            continue;
        }
        if (entry.writes == Product::None || !includes(known, entry.writes | entry.reads) ||
            (static_cast<std::uint64_t>(declared) & static_cast<std::uint64_t>(entry.writes)) != 0)
            throw error("Frame products must be named and have a single producer.");
        declared = declared | entry.writes;
        if (!entry.execute) {
            if (retained_product(static_cast<Stage>(index), availability) != entry.writes || !includes(published, entry.writes))
                throw error("Skipped frame producer has no valid retained product.");
            continue;
        }
        if (!includes(ready, entry.reads))
            throw error("Frame input is missing or produced too late.");
        if ((static_cast<std::uint64_t>(published) & static_cast<std::uint64_t>(entry.writes)) != 0)
            throw error("Frame product cannot be both retained and regenerated.");
        ready = ready | entry.writes;
        writes = writes | entry.writes;
    }
    if (!includes(declared, published) || !includes(pass(Stage::Preview).writes, Product::DisplayImage) ||
        (available() && (output_product == Product::None || !includes(pass(Stage::Preview).reads, output_product))))
        throw std::logic_error("Frame publication or final display has no declared source.");
    return writes;
}

bool FramePassCursor::next(Stage stage) {
    if (next_ != static_cast<unsigned>(stage) || next_ > stages.size())
        throw std::logic_error("Frame recording diverged from the checked pass order.");
    ++next_;
    return stage != Stage::Count && plan_.executes(stage);
}

void FramePlan::disable_depth_prediction() {
    if (effective.depth_prediction == DepthPrediction::Off)
        return;
    effective.depth_prediction = DepthPrediction::Off;
    published = static_cast<Product>(static_cast<std::uint64_t>(published) & ~static_cast<std::uint64_t>(Product::PreviousDepthPyramid));
    depth_prediction_fallback = FrameFallback::DepthHistoryUnavailable;
    schedule_coverage(*this, true);
}

void FramePlan::set_probes_cached(bool const cached) {
    if (!pass(Stage::Probes).required)
        return;
    availability.probes_cached = cached;
    resolve_cache(*this, Stage::Probes);
    if (includes(pass(Stage::Probes).reads, Product::SkyRadiance))
        schedule_atmosphere(*this);
}

void FramePlan::set_reference_cached(bool const cached) {
    auto& reference = passes[static_cast<unsigned>(Stage::Reference)];
    if (!reference.required)
        return;
    availability.reference_cached = cached;
    reference.writes = Product::ReferenceRadiance;
    resolve_cache(*this, Stage::Reference);
    if (includes(reference.reads, Product::SkyRadiance))
        schedule_atmosphere(*this);
}

bool same_temporal_lighting_inputs(FrameOptions const& left, FrameOptions const& right) {
    // Exposure remains a display input. Reflections are composed before temporal reconstruction.
    bool const filtered = left.technique == Technique::Filtered || left.technique == Technique::ContactHardening;
    return left.normal_comparison == right.normal_comparison && left.contribution_mask() == right.contribution_mask() &&
           left.technique == right.technique && left.directional_shadow_pages == right.directional_shadow_pages &&
           (!filtered || left.shadow_filter_scale == right.shadow_filter_scale) && left.primary_visibility == right.primary_visibility &&
           left.secondary.reduce_normals == right.secondary.reduce_normals && left.ambient_occlusion == right.ambient_occlusion &&
           (!left.ambient_occlusion || (left.ray_ambient_occlusion == right.ray_ambient_occlusion && left.ao_radius == right.ao_radius &&
                                        left.ao_intensity == right.ao_intensity &&
                                        (!left.ray_ambient_occlusion || left.ray_ao_sample_mask == right.ray_ao_sample_mask))) &&
           left.indirect_ray_budget == right.indirect_ray_budget && left.specular_indirect == right.specular_indirect &&
           (!left.has_reflections() || (left.reflection_range == right.reflection_range)) &&
           left.diffuse_indirect == right.diffuse_indirect &&
           (!left.uses_screen_diffuse() || (left.ssil_radius == right.ssil_radius && left.ssil_strength == right.ssil_strength)) &&
           (!left.uses_probes() || (left.probe_spacing == right.probe_spacing && left.probe_radius == right.probe_radius &&
                                    left.probe_strength == right.probe_strength));
}

std::wstring_view provider_label(FrameProvider const provider) {
    switch (provider) {
        case Provider::Unavailable:
            return L"Unavailable";
        case Provider::ShadowDepth:
            return L"Directional shadow depth";
        case Provider::HardShadows:
            return L"Hard shadows";
        case Provider::FilteredShadows:
            return L"Filtered shadows";
        case Provider::ContactHardeningShadows:
            return L"Contact-hardening shadows";
        case Provider::RayTracedShadows:
            return L"Ray-traced shadows";
        case Provider::IndirectDiagnostic:
            return L"Indirect lighting diagnostic";
        case Provider::UnoccludedLights:
            return L"Shadows off";
        case Provider::VisibilityBufferSurfaces:
            return L"Visibility buffer";
        case Provider::HardwareRaster:
            return L"Hardware rasterization";
        case Provider::ScreenSpaceOcclusion:
            return L"Screen-space AO";
        case Provider::RayTracedOcclusion:
            return L"Ray-traced AO";
        case Provider::SurfaceLighting:
            return L"Composable lighting";
        case Provider::FsrUpscaling:
            return L"FSR temporal upscaling";
        case Provider::TemporalLighting:
            return L"Temporal lighting";
        case Provider::ScreenSpaceReflections:
            return L"Screen-space reflections";
        case Provider::RayTracedReflections:
            return L"Software ray-traced reflections";
        case Provider::MaterialPreview:
            return L"Material preview";
        case Provider::SpecularIndirectOff:
            return L"Specular indirect off";
        case Provider::EnvironmentSpecular:
            return L"Environment specular";
        case Provider::EnvironmentDiffuse:
            return L"Environment diffuse";
        case Provider::ScreenSpaceDiffuse:
            return L"Screen-space indirect diffuse";
        case Provider::DiffuseIndirectOff:
            return L"Diffuse indirect off";
        case Provider::DiffuseProbes:
            return L"Diffuse probes";
        case Provider::PathIntegration:
            return L"Path integration";
        case Provider::SoftwarePrimary:
            return L"Software ray tracing";
    }
    return L"Unavailable";
}

std::vector<FrameFallback> FramePlan::fallback_reasons() const {
    // Read the resolved plan, including recording-time changes. A disabled
    // feature, empty scene or cache hit alone is not a provider failure.
    using enum FrameFallback;
    std::vector<FrameFallback> reasons;
    auto const                 add = [&](FrameFallback reason) {
        if (reason != None && !std::ranges::contains(reasons, reason))
            reasons.push_back(reason);
    };
    for (auto reason : {output_producer.fallback, primary.fallback, visibility.fallback, occlusion.fallback, specular.fallback,
                        diffuse.fallback, reconstruction.fallback, direct_sampling_fallback, generation_fallback, ray_layout_fallback,
                        ray_builder_fallback, depth_prediction_fallback})
        add(reason);
    if (!available())
        return reasons;

    if (availability.has_nontriangles) {
        // The guide pass includes native point and line coverage even with a
        // software triangle primary. Secondary and visibility rays have no tail.
        for (auto stage : {Stage::Reference, Stage::Lighting, Stage::Visibility, Stage::Probes, Stage::Reflections, Stage::Occlusion}) {
            // The optional projection searches only the linked triangle
            // mesh. The map still tests all of its native casters. A
            // software primary has a separate ray dependency in Lighting.
            bool const projects_map =
                (stage == Stage::Visibility || stage == Stage::Lighting) && can_project_receivers() && maps_shadows(effective.technique);
            if (includes(pass(stage).reads, Product::RayScene) && !projects_map)
                add(NonTriangleRayCoverage);
        }
    }
    if (!integrates_paths() && (pass(Stage::Lighting).required || pass(Stage::Probes).required || pass(Stage::Reflections).required)) {
        if (availability.has_medium_interfaces && effective.participating_media)
            add(UnsupportedMedia);
        if (availability.has_explicit_optical_interfaces && effective.transmission)
            add(ApproximateOpticalInterfaces);
        if (availability.has_unsupported_reflection_lobes && pass(Stage::Reflections).required)
            add(UnsupportedReflectionLobes);
    }
    if (integrates_paths()) {
        if (requested.output == Output::PathReference && (requested.indirect_debug != IndirectDebug::None || requested.shadow_receiver))
            add(ReferenceDiagnostics);
        if (requested.output == Output::PathReference && requested.contribution_mask() != 0U)
            add(ReferenceContributions);
        if (requested.ambient_occlusion || requested.has_reflections() ||
            requested.diffuse_indirect != scene::DiffuseIndirect::Environment || requested.technique != Technique::Hard)
            add(PathOwnsLighting);
        if (requested.reference_denoise && !effective.reference_denoise)
            add(ReferenceDenoiseBypassed);
        if (requested.mesh_light_sampling && !effective.mesh_light_sampling)
            add(effective.reference_bounces < 2U ? MeshLightBounceLimit : MeshLightNoReceiver);
    }
    if (requested.directional_shadow_pages && !availability.directional_pages_supported && pass(Stage::Visibility).required &&
        pass(Stage::Shadow).required) {
        add(DirectionalPagesUnavailable);
    }
    if (availability.has_instances) {
        if (requested.output != Output::ShadowMap && requested.output != Output::PathReference) {
            if (requested.gpu_occlusion_culling && !effective.gpu_occlusion_culling &&
                (effective.software_primary() || consumes_occlusion_results()))
                add(effective.software_primary() ? RasterCullingRequired : DepthPyramidUnavailable);
            if (requested.mesh_cluster_culling && !effective.mesh_cluster_culling)
                add(MeshClustersUnavailable);
        }
        if (requested.gpu_shadow_culling && !effective.gpu_shadow_culling && (executes(Stage::Shadow) || executes(Stage::LocalShadows)))
            add(ShadowCullingUnavailable);
        if (requested.wave_culling && !effective.wave_culling &&
            (executes(Stage::Culling) || executes(Stage::OcclusionCulling) || executes(Stage::ShadowCulling)))
            add(WaveCullingUnavailable);
    }
    if (requested.light_selection != AnalyticLightSelection::None && requested.light_selection != effective.light_selection)
        add(LightSelectionUnavailable);
    if (requested.split_material_resolve && !effective.split_material_resolve)
        add(availability.needs_extended_material    ? SplitMaterialLayoutUnavailable
            : availability.split_material_supported ? SplitMaterialUnavailable
                                                    : SplitMaterialStorageUnavailable);
    if ((requested.secondary.entries && !effective.secondary.entries) || (requested.secondary.measure && !effective.secondary.measure) ||
        (requested.secondary.reduce_normals && !effective.secondary.reduce_normals))
        add(SecondaryHitsUnavailable);
    if (requested.reproject_light_proposals && !effective.reproject_light_proposals)
        add(ProposalReuseUnavailable);
    return reasons;
}

std::wstring_view fallback_label(FrameFallback const fallback_reason) {
    switch (fallback_reason) {
        case FrameFallback::None:
            return {};
        case FrameFallback::TriangleVisibilityRequired:
            return L"Requires triangle-only raster visibility buffer";
        case FrameFallback::TriangleMeshRequired:
            return L"Triangle identity requires triangle-only geometry";
        case FrameFallback::NonTriangleRasterPrimary:
            return L"Points and lines use 1-pixel raster primary coverage; secondary rays use surfaces";
        case FrameFallback::MediumInterfacePrimary:
            return L"Participating media require independent camera rays";
        case FrameFallback::NonTriangleMediumTransport:
            return L"Path transport cannot combine medium interfaces with point or line primitives";
        case FrameFallback::RaySceneUnavailable:
            return L"Ray scene is unavailable";
        case FrameFallback::RayBuildPending:
            return L"Building mesh BVHs in the background";
        case FrameFallback::UpscalerUnavailable:
            return L"FSR provider is unavailable";
        case FrameFallback::OrthographicUpscaling:
            return L"FSR requires a perspective camera";
        case FrameFallback::IneligibleOcclusion:
            return L"Ambient occlusion applies only to environment diffuse lighting";
        case FrameFallback::PathUpscaling:
            return L"Path transport lacks temporal reconstruction inputs and reactive coverage for frame generation";
        case FrameFallback::NativeOutput:
            return L"Reference and diagnostic outputs bypass temporal reconstruction and frame generation";
        case FrameFallback::PresentationUnavailable:
            return L"Frame generation inputs are unavailable";
        case FrameFallback::VisibilityBudget:
            return L"Visibility geometry exceeds the available local memory budget";
        case FrameFallback::VisibilityAddressLimit:
            return L"Visibility geometry exceeds the 32-bit atlas address space";
        case FrameFallback::InsufficientProbeBudget:
            return L"A probe refresh needs at least 48 rays";
        case FrameFallback::ScreenDiffuseUnavailable:
            return L"Screen diffuse inputs exceed the available memory budget";
        case FrameFallback::SpecularResponseUnavailable:
            return L"Specular response is unavailable, retaining the environment";
        case FrameFallback::ReferenceSampling:
            return L"Path Reference evaluates every analytic light.";
        case FrameFallback::ReferenceDiagnostics:
            return L"Path Reference bypasses interactive lighting diagnostics.";
        case FrameFallback::NonTriangleRayCoverage:
            return L"Ray queries omit points and lines. Only raster primary visibility covers them.";
        case FrameFallback::UnsupportedMedia:
            return L"Composable lighting does not integrate authored volume media.";
        case FrameFallback::ApproximateOpticalInterfaces:
            return L"Composable transmission approximates oriented optical interfaces as slabs.";
        case FrameFallback::UnsupportedReflectionLobes:
            return L"Scene reflections cover opaque isotropic substrates only. Directional lobes and view layers retain environment estimates.";
        case FrameFallback::ReferenceContributions:
            return L"Path Reference enables all transport contributions.";
        case FrameFallback::PathOwnsLighting:
            return L"Path transport replaces composable shadow, AO and indirect lighting methods.";
        case FrameFallback::ReferenceDenoiseBypassed:
            return L"Path Reference displays unfiltered radiance.";
        case FrameFallback::MeshLightNoReceiver:
            return L"No enabled path can sample emissive geometry at this bounce limit.";
        case FrameFallback::MeshLightBounceLimit:
            return L"Mesh light sampling needs at least two bounces.";
        case FrameFallback::RasterCullingRequired:
            return L"Camera occlusion culling requires raster primary visibility.";
        case FrameFallback::DepthPyramidUnavailable:
            return L"Camera occlusion culling has no depth pyramid. All surviving draws are retained.";
        case FrameFallback::ShadowCullingUnavailable:
            return L"GPU shadow culling is unavailable. Shadow maps use direct draws.";
        case FrameFallback::DirectionalPagesUnavailable:
            return L"Directional detail requires a shadow-casting sun and page storage. Using cascades only.";
        case FrameFallback::WaveCullingUnavailable:
            return L"Wave operations are unavailable. Culling uses the scalar path.";
        case FrameFallback::MeshClustersUnavailable:
            return L"Mesh clusters require raster primary visibility and GPU camera culling.";
        case FrameFallback::DepthPredictionUnsupported:
            return L"Depth prediction requires a visibility buffer with both camera culling passes and composable lighting.";
        case FrameFallback::DepthHistoryUnavailable:
            return L"Depth prediction needs compatible previous visibility depth.";
        case FrameFallback::LightSelectionUnavailable:
            return L"The direct-light comparison is incompatible with this view or scene.";
        case FrameFallback::SplitMaterialUnavailable:
            return L"Split material resolve requires triangle visibility-buffer lighting without extra receiver outputs, inline local shadows or secondary hit processing.";
        case FrameFallback::SplitMaterialLayoutUnavailable:
            return L"Material properties exceed the split layout. Lighting uses the full fused evaluator.";
        case FrameFallback::SplitMaterialStorageUnavailable:
            return L"Split material storage is unavailable. Lighting evaluates the material directly.";
        case FrameFallback::SecondaryHitsUnavailable:
            return L"The secondary-lighting comparison cannot run as requested with the active providers and diagnostics.";
        case FrameFallback::ProposalReuseUnavailable:
            return L"Proposal reprojection needs reservoir reuse and opaque raster-assisted paths.";
        case FrameFallback::SpatialLightsUnsupported:
            return L"Using all lights. Spatial sampling requires opaque triangle surfaces in Final path lighting.";
        case FrameFallback::LightSlotUnavailable:
            return L"Shadow visibility unavailable. Select a light in the current scene.";
        case FrameFallback::IndirectViewUnavailable:
            return L"The selected indirect contribution is unavailable";
        case FrameFallback::PublishedRayLayout:
            return L"Using the layout and traversal order of the published ray scene";
        case FrameFallback::UnsupportedGpuLayout:
            return L"GPU node builds require Binary or Compressed BVH8";
        case FrameFallback::CpuNodeBuild:
            return L"The published ray scene uses CPU-built nodes";
        case FrameFallback::InvalidProbeGrid:
            return L"Probe settings or scene bounds are invalid";
        case FrameFallback::ProbeAtlasUnavailable:
            return L"Probe atlas storage was not admitted";
    }
    return {};
}
} // namespace tajs::renderer
