#pragma once

#include "engine/scene/document.h"

#include <array>

namespace tajs::renderer
    {
    enum class FrameDestination { Offscreen, Window };

    enum class Technique { Hard, Filtered, Soft, RayTraced };

    enum class Output
        {
        ShadowMap, Visibility, Lighting, Occlusion, Depth, Normals, Reflections, BaseColor, Roughness, Metallic, Emission, ProbeDiffuse,
        PathReference, MotionVectors, SurfaceId
        };

    enum class Stage : unsigned
        {
        Culling, Shadow, Surface, Visibility, Occlusion, Probes, Lighting, Reflections, Materials, Reference, Reconstruction, Preview, Count
        };

    struct FrameOptions
        {
        Technique technique             = Technique::Hard;
        Output    output                = Output::Lighting;
        bool      ambient_occlusion     = true;
        bool      ray_ambient_occlusion = false;
        bool      screen_reflections    = false;
        bool      hybrid_reflections    = false;
        bool      temporal_antialiasing = false;
        float     exposure_ev           = 0;
        float     ao_radius             = 1.15F;
        float     ao_intensity          = 2.4F;
        float     reflection_range      = 28;
        float     reflection_strength   = 0.35F;
        float     shadow_filter_scale   = 1;
        bool      gpu_frustum_culling   = true;
        unsigned  reference_samples     = 32;
        unsigned  reference_bounces     = 3;
        bool      diffuse_probes        = false;
        float     probe_spacing         = 1.25F;
        float     probe_radius          = 12.0F;
        float     probe_strength        = 1.0F;
        };

    FrameOptions frame_options(scene::RenderSettings const & settings);

    struct SceneUploadStats
        {
        unsigned    meshes_in_use     = 0;
        unsigned    mesh_uploads      = 0;
        unsigned    texture_uploads   = 0;
        std::size_t instance_bytes    = 0;
        bool        ray_tlas_rebuilt  = false;
        bool        ray_blas_uploaded = false;
        bool        ray_tlas_refitted = false;
        };

    struct PassTimings
        {
        std::array <double, static_cast <unsigned>(Stage::Count)> milliseconds{};
        std::array <bool, static_cast <unsigned>(Stage::Count)> available{};
        [[nodiscard]] double stage(Stage stage) const { return milliseconds[static_cast <unsigned>(stage)]; }
        [[nodiscard]] bool measured(Stage stage) const { return available[static_cast <unsigned>(stage)]; }
        };

    struct ShadowTechnique
        {
        wchar_t const * label;
        wchar_t const * file_stem;
        char const *    shader_file;
        };

    inline constexpr std::array techniques{
            ShadowTechnique{L"Hard shadows", L"hard", "HardVisibility.dxil"},
            ShadowTechnique{L"Filtered shadows", L"filtered", "FilteredVisibility.dxil"},
            ShadowTechnique{L"Contact-hardening shadows", L"soft", "SoftVisibility.dxil"},
            ShadowTechnique{L"Software ray-traced shadows", L"ray", "RayVisibility.dxil"}
            };

    struct PassOutput
        {
        wchar_t const * label;
        wchar_t const * file_stem;
        wchar_t const * name;
        unsigned        preview_mode;
        Stage           stage;
        };

    inline constexpr std::array outputs{
            PassOutput{L"Light depth", L"shadow-map", L"Shadow map", 1, Stage::Shadow},
            PassOutput{L"Direct-light visibility", L"visibility", L"Visibility mask", 1, Stage::Visibility},
            PassOutput{L"Composited scene", L"lighting", L"Final lighting", 0, Stage::Lighting},
            PassOutput{L"Ambient visibility", L"occlusion", L"Ambient occlusion", 1, Stage::Occlusion},
            PassOutput{L"Logarithmic camera depth", L"depth", L"Camera depth", 2, Stage::Surface},
            PassOutput{L"World-space surface normals", L"normals", L"Surface normals", 3, Stage::Surface},
            PassOutput{L"Reflected radiance and hit confidence", L"reflections", L"Screen reflections", 4, Stage::Reflections},
            PassOutput{L"Material base color", L"base-color", L"Base color", 5, Stage::Materials},
            PassOutput{L"Material roughness", L"roughness", L"Roughness", 1, Stage::Materials},
            PassOutput{L"Material metallic", L"metallic", L"Metallic", 1, Stage::Materials},
            PassOutput{L"Material emission", L"emission", L"Emission", 0, Stage::Materials},
            PassOutput{L"Diffuse lighting from world-space probes", L"probe-diffuse", L"Probe diffuse", 0, Stage::Probes},
            PassOutput{L"Progressive scene-linear software reference", L"path-reference", L"Path reference", 0, Stage::Reference},
            PassOutput{L"Current-to-previous surface motion", L"motion-vectors", L"Motion vectors", 6, Stage::Surface},
            PassOutput{L"Stable raster surface entity IDs", L"surface-id", L"Surface ID", 7, Stage::Surface}
            };

    inline constexpr std::array viewport_outputs{
            Output::Lighting,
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
            Output::SurfaceId
            };
    } // namespace tajs::renderer
