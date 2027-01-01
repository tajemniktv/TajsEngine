#pragma once

#include "engine/renderer/frame/transport_plan.h"
#include "engine/renderer/indirect/indirect_work.h"
#include "engine/renderer/shadows/shadow_stats.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

namespace tajs::renderer {
enum class RaySceneStatus { Unavailable, Empty, Populated };

struct FrameAvailability {
    bool operator==(FrameAvailability const&) const = default;

    RaySceneStatus ray_scene = RaySceneStatus::Unavailable;
    bool           has_instances = false;
    bool           has_local_shadow_views = false;
    // Publication preflight conservatively allows lights before scene evaluation.
    bool has_local_shadow_lights = true;
    bool has_shadow_casting_sun = true;
    // Only a published split cut can link camera pages to an existing
    // source. Preflight must not request rays for a map-only view.
    bool has_receiver_sources = false;
    bool directional_shadow_cached = false;
    bool local_shadows_cached = false;
    bool probes_cached = false;
    // Reuse the validated accumulation on a settled frame.
    bool                    reference_cached = false;
    bool                    probe_grid_valid = true;
    bool                    probe_atlas_supported = true;
    bool                    has_view_layers = false;
    bool                    fsr_available = false;
    bool                    perspective_camera = true;
    bool                    presentation_inputs = false;
    bool                    has_nontriangles = false;
    bool                    visibility_addressable = true;
    bool                    visibility_fits_budget = true;
    bool                    has_medium_interfaces = false;
    bool                    has_complex_path_transport = false;
    bool                    has_thin_path_transport = false;
    scene::RayGeometryMode  ray_geometry_mode = scene::RayGeometryMode::Rebuild;
    scene::RayBuildSettings ray_build{};
    bool                    ray_build_pending = false;
    bool                    wave_operations = false;
    bool                    shadow_culling_supported = true;
    bool                    directional_pages_supported = true;
    bool                    depth_pyramid_supported = true;
    bool                    screen_diffuse_supported = true;
    bool                    specular_response_supported = true;
    bool                    interactive_materials = false;
    bool                    receiver_lists_supported = false;
    // Publication planning may run before the light table exists.
    std::optional<unsigned> light_slots = std::nullopt;
    bool                    local_shadow_mask_supported = false;
    bool                    split_material_supported = true;
    bool                    ray_counters = false;
    bool                    secondary_supported = true;
    bool                    procedural_sky = false;
    bool                    atmosphere_cached = false;
    bool                    has_back_transmission = false;
    bool                    has_explicit_optical_interfaces = false;
    bool                    has_unsupported_reflection_lobes = false;
    bool                    needs_extended_material = false;
};

#if __has_cpp_attribute(clang::flag_enum)
// A pass may read or write a combination of products.
enum class [[clang::flag_enum]] FrameProduct : std::uint64_t;
#endif

enum class FrameProduct : std::uint64_t {
    None = 0,
    RasterScene = 1U << 0,
    RayScene = 1U << 1,
    VisibleInstances = 1U << 2,
    DirectionalShadow = 1U << 3,
    LocalShadows = 1U << 4,
    CameraDepth = 1U << 5,
    SurfaceNormals = 1U << 6,
    GeometricNormals = 1U << 7,
    MotionVectors = 1U << 8,
    SurfaceId = 1U << 9,
    Visibility = 1U << 10,
    Occlusion = 1U << 11,
    ProbeAtlas = 1U << 12,
    ProbeDiffuse = 1U << 13,
    Lighting = 1U << 14,
    Reflections = 1U << 15,
    MaterialPreview = 1U << 16,
    ReferenceRadiance = 1U << 17,
    ReconstructedLighting = 1U << 18,
    DisplayImage = 1U << 19,
    OpaqueRadiance = 1U << 20,
    CompositedRadiance = 1U << 21,
    DenoisedRadiance = 1U << 22,
    SurfaceMaterial = 1U << 23,
    PrimitiveVisibility = 1U << 24,
    DepthPyramid = 1U << 25,
    OcclusionVisibleInstances = 1U << 26,
    UpscaledRadiance = 1U << 27,
    PresentationGuides = 1U << 28,
    ScreenDiffuseInputs = 1U << 29,
    ExposureState = 1U << 30,
    ShadowDraws = 1U << 31,
    SpecularResponse = 1ULL << 32,
    ReceiverLights = 1ULL << 33,
    Sky = 1ULL << 34,
    SkyRadiance = 1ULL << 35,
    OpaqueSurfaceId = 1ULL << 36,
    PreviousDepthPyramid = 1ULL << 37,
    PredictedDepth = 1ULL << 38,
    PresentationLayers = 1ULL << 39,
    ReflectionSource = 1ULL << 40,
    LocalShadowMask = 1ULL << 41,
    EvaluatedMaterial = 1ULL << 42,
};

constexpr FrameProduct operator|(FrameProduct left, FrameProduct right) {
    return static_cast<FrameProduct>(static_cast<std::uint64_t>(left) | static_cast<std::uint64_t>(right));
}

constexpr bool includes(FrameProduct products, FrameProduct required) {
    return (static_cast<std::uint64_t>(products) & static_cast<std::uint64_t>(required)) == static_cast<std::uint64_t>(required);
}

// These are logical versions. Some share a physical attachment, for
// example sky and lit geometry, or the opaque and layered picking IDs.
struct FrameProductInfo {
    FrameProduct product;
    char const*  name;
    char const*  external_consumer = nullptr;
};

[[nodiscard]] std::span<FrameProductInfo const> frame_products();

enum class FrameProvider {
    Unavailable,
    ShadowDepth,
    HardShadows,
    FilteredShadows,
    ContactHardeningShadows,
    RayTracedShadows,
    HardwareRaster,
    ScreenSpaceOcclusion,
    RayTracedOcclusion,
    SurfaceLighting,
    TemporalLighting,
    ScreenSpaceReflections,
    MaterialPreview,
    EnvironmentSpecular,
    SpecularIndirectOff,
    EnvironmentDiffuse,
    ScreenSpaceDiffuse,
    DiffuseProbes,
    PathIntegration,
    SoftwarePrimary,
    VisibilityBufferSurfaces,
    FsrUpscaling,
    UnoccludedLights,
    DiffuseIndirectOff,
    RayTracedReflections,
    IndirectDiagnostic
};

enum class FrameFallback {
    None,
    RaySceneUnavailable,
    InvalidProbeGrid,
    ProbeAtlasUnavailable,
    UpscalerUnavailable,
    OrthographicUpscaling,
    PathUpscaling,
    IneligibleOcclusion,
    TriangleVisibilityRequired,
    TriangleMeshRequired,
    NonTriangleRasterPrimary,
    MediumInterfacePrimary,
    NonTriangleMediumTransport,
    NativeOutput,
    PresentationUnavailable,
    RayBuildPending,
    PublishedRayLayout,
    UnsupportedGpuLayout,
    CpuNodeBuild,
    VisibilityAddressLimit,
    VisibilityBudget,
    InsufficientProbeBudget,
    ScreenDiffuseUnavailable,
    SpecularResponseUnavailable,
    IndirectViewUnavailable,
    LightSlotUnavailable,
    SpatialLightsUnsupported,
    PathOwnsLighting,
    ReferenceContributions,
    ReferenceSampling,
    ReferenceDiagnostics,
    NonTriangleRayCoverage,
    UnsupportedMedia,
    ApproximateOpticalInterfaces,
    UnsupportedReflectionLobes,
    ReferenceDenoiseBypassed,
    MeshLightBounceLimit,
    MeshLightNoReceiver,
    RasterCullingRequired,
    DepthPyramidUnavailable,
    ShadowCullingUnavailable,
    DirectionalPagesUnavailable,
    WaveCullingUnavailable,
    MeshClustersUnavailable,
    DepthPredictionUnsupported,
    DepthHistoryUnavailable,
    LightSelectionUnavailable,
    SplitMaterialUnavailable,
    SplitMaterialStorageUnavailable,
    SplitMaterialLayoutUnavailable,
    SecondaryHitsUnavailable,
    ProposalReuseUnavailable,
};

struct ProviderChoice {
    FrameProvider requested = FrameProvider::Unavailable;
    FrameProvider effective = FrameProvider::Unavailable;
    FrameFallback fallback = FrameFallback::None;

    bool operator==(ProviderChoice const&) const = default;
};

struct FramePass {
    FrameProduct reads = FrameProduct::None;
    FrameProduct writes = FrameProduct::None;
    bool         required = false;
    bool         execute = false;
};

struct GeometryInventory;
struct FramePlan {
    std::shared_ptr<GeometryInventory const> geometry_sources;
    // Device and scene facts before admission, then the constraints used by the final plan.
    FrameAvailability                                          capabilities;
    FrameAvailability                                          availability;
    FrameOptions                                               requested;
    FrameOptions                                               effective;
    std::array<FramePass, static_cast<unsigned>(Stage::Count)> passes{};
    // Logical inputs supplied by scene publication and persistent products retained by the renderer.
    FrameProduct   published = FrameProduct::None;
    FrameProduct   output_product = FrameProduct::None;
    ProviderChoice output_producer;
    ProviderChoice visibility;
    ProviderChoice occlusion;
    ProviderChoice specular;
    ProviderChoice diffuse;
    ProviderChoice primary;
    ProviderChoice reconstruction;
    FrameFallback  depth_prediction_fallback = FrameFallback::None;
    FrameFallback  direct_sampling_fallback = FrameFallback::None;
    FrameFallback  generation_fallback = FrameFallback::None;
    FrameFallback  ray_layout_fallback = FrameFallback::None;
    FrameFallback  ray_builder_fallback = FrameFallback::None;
    // The first dependency that prevents streaming, even while the ray
    // scene is still building and this frame executes a fallback.
    std::optional<Stage> full_material_reader;
    bool                 uses_probes = false;
    unsigned             dirty_shadow_views = 0;
    unsigned             gpu_shadow_views = 0;
    LocalShadowPageStats shadow_work;
    DirectionalPageStats directional_pages;
    IndirectWork         indirect;
    // Recording fills these from the view that actually consumes the guides.
    bool          previous_surface_available = false;
    bool          temporal_history_used = false;
    bool          lighting_history_invalidated = false;
    bool          trace_local_shadows = false;
    bool          compact_material = false;
    bool          composite_reflections = false;
    bool          composite_radiance = false;
    TransportPlan transport;
    bool          complex_path_transport = false;
    bool          thin_path_transport = false;
    bool          shared_surfaces = false;

    [[nodiscard]] bool integrates_paths() const { return transport.paths != 0U; }
    [[nodiscard]] bool path_uses_surface() const { return integrates_paths() && primary.effective == FrameProvider::HardwareRaster; }

    [[nodiscard]] FramePass const& pass(Stage stage) const { return passes[static_cast<unsigned>(stage)]; }
    [[nodiscard]] bool executes(Stage const stage) const { return pass(stage).execute; }
    // A submission has one counter buffer. Preserve path, reflection and AO
    // priority. A receiver probe owns the same visibility UAV.
    [[nodiscard]] Stage ray_counter_stage() const {
        if (pass(Stage::Reference).required)
            return Stage::Reference;
        if (pass(Stage::Reflections).required && scene::traces_specular(effective.specular_indirect))
            return Stage::Reflections;
        if (pass(Stage::Occlusion).required && effective.ray_ambient_occlusion)
            return Stage::Occlusion;
        if (pass(Stage::Visibility).required && traces_shadows(effective.technique) && effective.visibility_buffer() &&
            !effective.shadow_receiver) {
            return Stage::Visibility;
        }
        return Stage::Count;
    }
    [[nodiscard]] bool has_camera_depth() const { return executes(Stage::DepthPrepass) || executes(Stage::Surface); }
    [[nodiscard]] bool consumes_occlusion_results() const {
        return availability.has_nontriangles || requested.capture_occlusion_counts ||
               (requested.depth_prediction != DepthPrediction::Off && requested.gpu_frustum_culling && !integrates_paths());
    }
    [[nodiscard]] unsigned guide_mask() const;
    [[nodiscard]] bool connected_sun_shadows() const {
        return effective.normal_comparison.relief == ReliefMode::Connected && traces_shadows(effective.technique) &&
               availability.has_shadow_casting_sun && analytic_lighting_enabled();
    }
    [[nodiscard]] bool inline_local_shadows() const { return trace_local_shadows && !executes(Stage::LocalShadowMask); }
    [[nodiscard]] bool can_project_receivers() const {
        return effective.visibility_buffer() && availability.has_receiver_sources && availability.ray_scene == RaySceneStatus::Populated;
    }
    [[nodiscard]] bool needs_diffuse_response() const {
        // A standalone probe view writes one target. The allocation diagnostic
        // borrows the diffuse pair only when writing probe and base lighting together.
        auto const outputs = pass(Stage::Lighting).writes;
        return includes(outputs, FrameProduct::ScreenDiffuseInputs) ||
               includes(outputs, FrameProduct::Lighting | FrameProduct::ProbeDiffuse);
    }
    [[nodiscard]] bool analytic_lighting_enabled() const {
        // Paths can evaluate dielectric transmission on an analytic connection.
        // Composable lighting supports only the diffuse back-side approximation.
        return effective.allows_analytic_lighting(availability.has_back_transmission || complex_path_transport || thin_path_transport);
    }
    [[nodiscard]] bool available() const { return output_producer.effective != FrameProvider::Unavailable; }
    [[nodiscard]] char const* path_integrator() const {
        return complex_path_transport ? "optical_media" : thin_path_transport ? "thin_surface" : "opaque_vacuum";
    }
    // Includes provider and option constraints in display order, once per reason.
    [[nodiscard]] std::vector<FrameFallback> fallback_reasons() const;
    // Called after resource admission and cache decisions, before recording.
    // Throws for missing inputs or multiple owners of a logical version.
    [[nodiscard]] FrameProduct checked_writes() const;
    void disable_depth_prediction();
    void set_probes_cached(bool cached);
    void set_reference_cached(bool cached);
};

// The recorder visits each stage boundary once, in the same order used by
// checked_writes(). A cached or inactive stage has no commands to record.
class FramePassCursor {
public:
    explicit FramePassCursor(FramePlan const& plan) : plan_(plan) {}
    [[nodiscard]] bool next(Stage stage);

private:
    FramePlan const& plan_;
    unsigned         next_ = 0;
};

// Geometry publication and planning need identical numeric limits before provider admission.
[[nodiscard]] FrameOptions resolve_work_limits(FrameOptions requested);
FramePlan make_frame_plan(FrameOptions requested, FrameAvailability const& availability);
// Shared admission before backend preparation and after capability discovery.
[[nodiscard]] FrameFallback reconstruction_constraint(FrameOptions const& requested, bool perspective);

// A publication request anticipates successful admission. A missing atlas must
// never suppress the very request needed to build it.
struct FramePublication {
    bool                 ray_scene = false;
    bool                 defer_rays = false;
    bool                 terrain_cell_proxies = false;
    unsigned             mip_upload_kib = 0;
    std::optional<Stage> full_material_reader;

    // Consumers of an immutable publication, including cached products.
    // Camera rejection never removes a caster or a probe's offscreen input.
    std::array<bool, static_cast<unsigned>(Stage::Count)> ray_readers{};
    bool                                                  directional_casters = false, local_casters = false;
    [[nodiscard]] bool requires_rays(Stage stage) const { return ray_readers.at(static_cast<unsigned>(stage)); }
    [[nodiscard]] bool permits_camera_cut() const {
        // Secondary rays use page-zero sources independently of camera detail.
        return !requires_rays(Stage::Reference);
    }
};
[[nodiscard]] FramePublication frame_publication(FrameOptions const& request, bool has_back_transmission = true,
                                                 bool has_shadow_lights = true);
[[nodiscard]] inline bool frame_needs_ray_scene(FrameOptions const& request) { return frame_publication(request).ray_scene; }

// Project dependency hints use a fully capable Final view, independent of
// the last viewport, its temporary fallbacks, and saved diagnostic overrides.
[[nodiscard]] scene::RenderExtraction render_extraction(scene::RenderSettings const& settings);

struct ProjectRenderPlan {
    explicit ProjectRenderPlan(scene::RenderSettings const& settings);
    FramePlan        final;
    FramePublication publication;
    [[nodiscard]] std::string inactive_reason(std::string_view key) const;
};

unsigned path_extent(unsigned output, unsigned base, float scale);
bool frame_uses_path_transport(FrameOptions const& requested);
bool same_temporal_lighting_inputs(FrameOptions const& left, FrameOptions const& right);
std::wstring_view provider_label(FrameProvider provider);
std::wstring_view fallback_label(FrameFallback fallback_reason);
} // namespace tajs::renderer
