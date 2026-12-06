#include "engine/renderer/frame/frame_plan.h"

namespace tajs::renderer
    {
    namespace
        {
        using Product  = FrameProduct;
        using Provider = FrameProvider;

        FramePass & pass(FramePlan & plan, Stage stage)
            {
            return plan . passes[static_cast <unsigned>(stage)];
            }

        void schedule(FramePlan & plan, Stage const stage, Product const reads, Product const writes, bool const execute = true)
            {
            pass(plan, stage) = {.reads = reads, .writes = writes, .required = true, .execute = execute};
            }

        void set_cached(FramePlan & plan, Stage const stage, Product product, bool const cached)
            {
            auto & entry = pass(plan, stage);
            if (!entry . required)
                {
                return;
                }
            entry . execute      = !cached;
            auto const published = static_cast <std::uint32_t>(plan . published);
            auto const bit       = static_cast <std::uint32_t>(product);
            plan . published     = static_cast <Product>(cached ? published | bit : published & ~bit);
            }

        ProviderChoice unchanged(Provider const provider)
            {
            return {.requested = provider, .effective = provider};
            }

        ProviderChoice fallback(Provider const requested, Provider const effective = Provider::Unavailable)
            {
            return {.requested = requested, .effective = effective, .fallback = FrameFallback::RaySceneUnavailable};
            }

        Provider shadow_provider(Technique const technique)
            {
            switch (technique)
                {
                case Technique::Hard:
                    return Provider::HardShadows;
                case Technique::Filtered:
                    return Provider::FilteredShadows;
                case Technique::Soft:
                    return Provider::ContactHardeningShadows;
                case Technique::RayTraced:
                    return Provider::RayTracedShadows;
                }
            return Provider::Unavailable;
            }

        bool uses_lighting(Output const output)
            {
            return output == Output::Lighting || output == Output::Reflections;
            }

        bool uses_visibility(Output const output)
            {
            return uses_lighting(output) || output == Output::Visibility;
            }

        bool uses_occlusion(FrameOptions const & options)
            {
            return options . output == Output::Occlusion || (uses_lighting(options . output) && options . ambient_occlusion);
            }

        bool uses_probes(FrameOptions const & options)
            {
            return options . output == Output::ProbeDiffuse || (uses_lighting(options . output) && options . diffuse_probes);
            }

        bool uses_reflections(FrameOptions const & options)
            {
            return options . output == Output::Reflections || (options . output == Output::Lighting && options . screen_reflections);
            }

        void describe_output(FramePlan & plan)
            {
            switch (plan . requested . output)
                {
                case Output::ShadowMap:
                    plan . output_product = Product::DirectionalShadow;
                    plan . output_producer = unchanged(Provider::ShadowDepth);
                    break;
                case Output::Visibility:
                    plan . output_product = Product::Visibility;
                    plan . output_producer = plan . visibility;
                    break;
                case Output::Lighting:
                    {
                    bool const temporal    = plan . effective . temporal_antialiasing;
                    plan . output_product  = temporal ? Product::ReconstructedLighting : Product::Lighting;
                    plan . output_producer = unchanged(temporal ? Provider::TemporalLighting : Provider::RasterLighting);
                    break;
                    }
                case Output::Occlusion:
                    plan . output_product = Product::Occlusion;
                    plan . output_producer = plan . occlusion;
                    break;
                case Output::Depth:
                    plan . output_product = Product::CameraDepth;
                    plan . output_producer = unchanged(Provider::CameraSurfaces);
                    break;
                case Output::Normals:
                    plan . output_product = Product::SurfaceNormals;
                    plan . output_producer = unchanged(Provider::CameraSurfaces);
                    break;
                case Output::Reflections:
                    plan . output_product = Product::Reflections;
                    plan . output_producer = plan . reflections;
                    break;
                case Output::BaseColor:
                case Output::Roughness:
                case Output::Metallic:
                case Output::Emission:
                    plan . output_product = Product::MaterialPreview;
                    plan . output_producer = unchanged(Provider::RasterMaterial);
                    break;
                case Output::ProbeDiffuse:
                    plan . output_product = Product::ProbeDiffuse;
                    plan . output_producer = plan . diffuse;
                    break;
                case Output::PathReference:
                    plan . output_product = Product::ReferenceRadiance;
                    plan . output_producer = includes(plan . published, Product::RayScene) ?
                                                 unchanged(Provider::SoftwarePath) :
                                                 fallback(Provider::SoftwarePath);
                    break;
                case Output::MotionVectors:
                    plan . output_product = Product::MotionVectors;
                    plan . output_producer = unchanged(Provider::CameraSurfaces);
                    break;
                case Output::SurfaceId:
                    plan . output_product = Product::SurfaceId;
                    plan . output_producer = unchanged(Provider::CameraSurfaces);
                    break;
                }
            }
        } // namespace

    bool frame_needs_ray_scene(FrameOptions requested)
        {
        return requested . output == Output::PathReference || uses_probes(requested) ||
               (uses_visibility(requested . output) && requested . technique == Technique::RayTraced) ||
               (uses_occlusion(requested) && requested . ray_ambient_occlusion) ||
               (uses_reflections(requested) && requested . hybrid_reflections);
        }

    FramePlan make_frame_plan(FrameOptions requested, FrameAvailability const & availability)
        {
        FramePlan plan{};
        plan . requested     = requested;
        plan . effective     = requested;
        plan . published     = Product::RasterScene;
        bool const ray_ready = availability . ray_scene != RaySceneStatus::Unavailable;
        if (ray_ready)
            {
            plan . published = plan . published | Product::RayScene;
            }

        auto const output                        = requested . output;
        bool const scene_lighting                = uses_lighting(output);
        bool const visibility                    = uses_visibility(output);
        bool const occlusion                     = uses_occlusion(requested);
        bool const reflections                   = uses_reflections(requested);
        bool const probes                        = uses_probes(requested);
        bool const ray_shadows                   = visibility && requested . technique == Technique::RayTraced;
        plan . effective . temporal_antialiasing = output == Output::Lighting && requested . temporal_antialiasing;
        plan . composite_reflections             = output == Output::Lighting && requested . screen_reflections;

        if (visibility)
            {
            plan . visibility = unchanged(shadow_provider(requested . technique));
            if (ray_shadows && !ray_ready)
                {
                plan . effective . technique = Technique::Hard;
                plan . visibility            = fallback(Provider::RayTracedShadows, Provider::HardShadows);
                }
            }
        if (occlusion)
            {
            plan . occlusion = unchanged(requested . ray_ambient_occlusion ? Provider::RayTracedOcclusion : Provider::ScreenSpaceOcclusion);
            if (requested . ray_ambient_occlusion && !ray_ready)
                {
                plan . occlusion = fallback(Provider::RayTracedOcclusion, Provider::ScreenSpaceOcclusion);
                }
            }
        if (reflections)
            {
            plan . reflections = unchanged(requested . hybrid_reflections ? Provider::HybridReflections : Provider::ScreenSpaceReflections);
            if (requested . hybrid_reflections && !ray_ready)
                {
                plan . reflections = fallback(Provider::HybridReflections, Provider::ScreenSpaceReflections);
                }
            }
        if (probes)
            {
            plan . diffuse = unchanged(Provider::DiffuseProbes);
            auto const fallback_diffuse = scene_lighting ? Provider::EnvironmentDiffuse : Provider::Unavailable;
            if (!ray_ready)
                {
                plan . diffuse = fallback(Provider::DiffuseProbes, fallback_diffuse);
                }
            else if (!availability . probe_grid_valid)
                {
                plan . diffuse = {.requested = Provider::DiffuseProbes, .effective = fallback_diffuse, .fallback = FrameFallback::InvalidProbeGrid};
                }
            }
        else if (scene_lighting)
            {
            plan . diffuse = unchanged(Provider::EnvironmentDiffuse);
            }
        plan . uses_probes                       = plan . diffuse . effective == Provider::DiffuseProbes;
        plan . effective . ambient_occlusion     = scene_lighting && requested . ambient_occlusion;
        plan . effective . ray_ambient_occlusion = plan . occlusion . effective == Provider::RayTracedOcclusion;
        plan . effective . hybrid_reflections    = plan . reflections . effective == Provider::HybridReflections;
        plan . effective . diffuse_probes        = scene_lighting && plan . uses_probes;

        describe_output(plan);
        if (visibility && plan . visibility . effective == Provider::Unavailable)
            {
            plan . output_producer . effective = Provider::Unavailable;
            }
        if (!plan . available())
            {
            schedule(plan, Stage::Preview, Product::None, Product::DisplayImage);
            return plan;
            }

        bool const reference             = output == Output::PathReference;
        bool const surfaces              = !reference && output != Output::ShadowMap;
        bool const culling               = surfaces && availability . has_instances && requested . gpu_frustum_culling;
        bool const raster_visibility     = visibility && plan . effective . technique != Technique::RayTraced;
        bool const directional_map       = output == Output::ShadowMap || raster_visibility;
        bool const local_maps            = scene_lighting && raster_visibility && availability . has_local_shadow_views;
        plan . update_directional_shadow = directional_map && !availability . directional_shadow_cached;
        plan . update_local_shadows      = local_maps && !availability . local_shadows_cached;
        if (directional_map || local_maps)
            {
            auto const writes = (plan . update_directional_shadow ? Product::DirectionalShadow : Product::None) |
                                (plan . update_local_shadows ? Product::LocalShadows : Product::None);
            schedule(plan, Stage::Shadow, Product::RasterScene, writes, writes != Product::None);
            if (directional_map && availability . directional_shadow_cached)
                {
                plan . published = plan . published | Product::DirectionalShadow;
                }
            if (local_maps && availability . local_shadows_cached)
                {
                plan . published = plan . published | Product::LocalShadows;
                }
            }
        auto const geometry = Product::RasterScene | (culling ? Product::VisibleInstances : Product::None);
        if (culling)
            {
            schedule(plan, Stage::Culling, Product::RasterScene, Product::VisibleInstances);
            }
        if (surfaces)
            {
            schedule(
                     plan,
                     Stage::Surface,
                     geometry,
                     Product::CameraDepth | Product::SurfaceNormals | Product::GeometricNormals |
                     Product::MotionVectors | Product::SurfaceId
                    );
            }
        if (visibility)
            {
            auto const source = raster_visibility ? geometry | Product::DirectionalShadow : Product::RayScene | Product::GeometricNormals;
            schedule(plan, Stage::Visibility, source | Product::CameraDepth, Product::Visibility);
            }
        if (occlusion)
            {
            auto const source = plan . effective . ray_ambient_occlusion ?
                                    Product::RayScene | Product::GeometricNormals :
                                    Product::SurfaceNormals;
            schedule(plan, Stage::Occlusion, source | Product::CameraDepth, Product::Occlusion);
            }
        if (plan . uses_probes)
            {
            schedule(plan, Stage::Probes, Product::RasterScene | Product::RayScene, Product::ProbeAtlas);
            plan . set_probes_cached(availability . probes_cached);
            }
        if (output == Output::ProbeDiffuse)
            {
            schedule(plan, Stage::Lighting, geometry | Product::CameraDepth | Product::ProbeAtlas, Product::ProbeDiffuse);
            }
        else if (scene_lighting)
            {
            auto inputs = geometry | Product::CameraDepth | Product::Visibility;
            if (plan . effective . ambient_occlusion)
                {
                inputs = inputs | Product::Occlusion;
                }
            if (plan . uses_probes)
                {
                inputs = inputs | Product::ProbeAtlas;
                }
            if (local_maps)
                {
                inputs = inputs | Product::LocalShadows;
                }
            if (!raster_visibility)
                {
                inputs = inputs | Product::RayScene;
                }
            schedule(plan, Stage::Lighting, inputs, Product::Lighting);
            }
        if (reflections)
            {
            auto inputs = Product::Lighting | Product::CameraDepth | Product::SurfaceNormals;
            if (plan . effective . hybrid_reflections)
                {
                inputs = inputs | Product::RayScene | Product::GeometricNormals;
                }
            schedule(plan, Stage::Reflections, inputs, Product::Reflections);
            }
        if (plan . output_product == Product::MaterialPreview)
            {
            schedule(plan, Stage::Materials, geometry | Product::CameraDepth, Product::MaterialPreview);
            }
        if (reference)
            {
            schedule(plan, Stage::Reference, Product::RayScene | Product::RasterScene, Product::ReferenceRadiance);
            plan . set_reference_saturated(availability . reference_saturated);
            }
        if (plan . effective . temporal_antialiasing)
            {
            schedule(
                     plan,
                     Stage::Reconstruction,
                     Product::Lighting | Product::CameraDepth | Product::MotionVectors |
                     Product::SurfaceId,
                     Product::ReconstructedLighting
                    );
            }
        auto const display_inputs = plan . output_product | (plan . composite_reflections ? Product::Reflections : Product::None);
        schedule(plan, Stage::Preview, display_inputs, Product::DisplayImage);
        return plan;
        }

    void FramePlan::set_probes_cached(bool const cached)
        {
        set_cached(*this, Stage::Probes, Product::ProbeAtlas, cached);
        }

    void FramePlan::set_reference_saturated(bool const saturated)
        {
        set_cached(*this, Stage::Reference, Product::ReferenceRadiance, saturated);
        }

    bool same_temporal_lighting_inputs(FrameOptions const & left, FrameOptions const & right)
        {
        // Exposure and reflected radiance are display inputs. Only the resolved lighting is accumulated.
        bool const filtered = left . technique == Technique::Filtered || left . technique == Technique::Soft;
        return left . technique == right . technique && (!filtered || left . shadow_filter_scale == right . shadow_filter_scale) &&
               left . ambient_occlusion == right . ambient_occlusion &&
               (!left . ambient_occlusion || (left . ray_ambient_occlusion == right . ray_ambient_occlusion &&
                                              left . ao_radius == right . ao_radius && left . ao_intensity == right . ao_intensity)) &&
               left . diffuse_probes == right . diffuse_probes &&
               (!left . diffuse_probes || (left . probe_spacing == right . probe_spacing &&
                                           left . probe_radius == right . probe_radius && left . probe_strength == right . probe_strength));
        }

    std::wstring_view provider_label(FrameProvider const provider)
        {
        switch (provider)
            {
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
            case Provider::CameraSurfaces:
                return L"Camera surfaces";
            case Provider::ScreenSpaceOcclusion:
                return L"Screen-space AO";
            case Provider::RayTracedOcclusion:
                return L"Ray-traced AO";
            case Provider::RasterLighting:
                return L"Raster lighting";
            case Provider::TemporalLighting:
                return L"Temporal lighting";
            case Provider::ScreenSpaceReflections:
                return L"Screen-space reflections";
            case Provider::HybridReflections:
                return L"Hybrid reflections";
            case Provider::RasterMaterial:
                return L"Raster material";
            case Provider::EnvironmentDiffuse:
                return L"Environment diffuse";
            case Provider::DiffuseProbes:
                return L"Diffuse probes";
            case Provider::SoftwarePath:
                return L"Software path reference";
            }
        return L"Unavailable";
        }

    std::wstring_view fallback_label(FrameFallback const fallback_reason)
        {
        switch (fallback_reason)
            {
            case FrameFallback::None:
                return {};
            case FrameFallback::RaySceneUnavailable:
                return L"Ray scene is unavailable";
            case FrameFallback::InvalidProbeGrid:
                return L"Probe settings or scene bounds are invalid";
            }
        return {};
        }
    } // namespace tajs::renderer
