#pragma once

#include "engine/renderer/frame/frame_options.h"

#include <cstdint>
#include <string_view>

namespace tajs::renderer
    {
    enum class RaySceneStatus { Unavailable, Empty, Populated };

    struct FrameAvailability
        {
        RaySceneStatus ray_scene                 = RaySceneStatus::Unavailable;
        bool           has_instances             = false;
        bool           has_local_shadow_views    = false;
        bool           directional_shadow_cached = false;
        bool           local_shadows_cached      = false;
        bool           probes_cached             = false;
        bool           reference_saturated       = false;
        bool           probe_grid_valid          = true;
        };

    enum class FrameProduct : std::uint32_t
        {
        None                  = 0,
        RasterScene           = 1U << 0,
        RayScene              = 1U << 1,
        VisibleInstances      = 1U << 2,
        DirectionalShadow     = 1U << 3,
        LocalShadows          = 1U << 4,
        CameraDepth           = 1U << 5,
        SurfaceNormals        = 1U << 6,
        GeometricNormals      = 1U << 7,
        MotionVectors         = 1U << 8,
        SurfaceId             = 1U << 9,
        Visibility            = 1U << 10,
        Occlusion             = 1U << 11,
        ProbeAtlas            = 1U << 12,
        ProbeDiffuse          = 1U << 13,
        Lighting              = 1U << 14,
        Reflections           = 1U << 15,
        MaterialPreview       = 1U << 16,
        ReferenceRadiance     = 1U << 17,
        ReconstructedLighting = 1U << 18,
        DisplayImage          = 1U << 19,
        };

    constexpr FrameProduct operator|(FrameProduct left, FrameProduct right)
        {
        return static_cast <FrameProduct>(static_cast <std::uint32_t>(left) | static_cast <std::uint32_t>(right));
        }

    constexpr bool includes(FrameProduct products, FrameProduct required)
        {
        return (static_cast <std::uint32_t>(products) & static_cast <std::uint32_t>(required)) ==
               static_cast <std::uint32_t>(required);
        }

    enum class FrameProvider
        {
        Unavailable, ShadowDepth, HardShadows, FilteredShadows, ContactHardeningShadows, RayTracedShadows,
        CameraSurfaces, ScreenSpaceOcclusion, RayTracedOcclusion, RasterLighting, TemporalLighting,
        ScreenSpaceReflections, HybridReflections, RasterMaterial, EnvironmentDiffuse, DiffuseProbes, SoftwarePath
        };

    enum class FrameFallback { None, RaySceneUnavailable, InvalidProbeGrid };

    struct ProviderChoice
        {
        FrameProvider requested = FrameProvider::Unavailable;
        FrameProvider effective = FrameProvider::Unavailable;
        FrameFallback fallback  = FrameFallback::None;

        bool operator==(ProviderChoice const &) const = default;
        };

    struct FramePass
        {
        FrameProduct reads    = FrameProduct::None;
        FrameProduct writes   = FrameProduct::None;
        bool         required = false;
        bool         execute  = false;
        };

    struct FramePlan
        {
        FrameOptions                                                 requested;
        FrameOptions                                                 effective;
        std::array <FramePass, static_cast <unsigned>(Stage::Count)> passes{};
        // Logical inputs supplied by scene publication and persistent products retained by the renderer.
        FrameProduct                                                 published      = FrameProduct::None;
        FrameProduct                                                 output_product = FrameProduct::None;
        ProviderChoice                                               output_producer;
        ProviderChoice                                               visibility;
        ProviderChoice                                               occlusion;
        ProviderChoice                                               reflections;
        ProviderChoice                                               diffuse;
        bool                                                         uses_probes               = false;
        bool                                                         update_directional_shadow = false;
        bool                                                         update_local_shadows      = false;
        bool                                                         composite_reflections     = false;

        [[nodiscard]] FramePass const & pass(Stage stage) const { return passes[static_cast <unsigned>(stage)]; }
        [[nodiscard]] bool              executes(Stage const stage) const { return pass(stage) . execute; }
        [[nodiscard]] bool              available() const { return output_producer . effective != FrameProvider::Unavailable; }
        void              set_probes_cached(bool cached);
        void              set_reference_saturated(bool saturated);
        };

    FramePlan         make_frame_plan(FrameOptions requested, FrameAvailability const & availability);
    bool              frame_needs_ray_scene(FrameOptions requested);
    bool              same_temporal_lighting_inputs(FrameOptions const & left, FrameOptions const & right);
    std::wstring_view provider_label(FrameProvider provider);
    std::wstring_view fallback_label(FrameFallback fallback_reason);
    } // namespace tajs::renderer
