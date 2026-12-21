#pragma once

#include "engine/graphics/memory/residency.h"
#include "engine/scene/render_world.h"
#include "engine/renderer/frame/frame_options.h"

namespace tajs::renderer {
// A request names the device policy that governs its optional work. Required
// source coverage never yields. Sharing a cut creates no second physical charge.
enum class GeometryQuality { Inactive, ExactSource, ProjectedError, WorldError, MatchedCamera };
// The provider supplies candidate cuts. It does not choose which readers
// accept them, dictate the payload encoding, or own the ray accelerator.
enum class GeometryProvider { ExactIndexed, IndexedClusters, WholeMesh, FixedPages, Virtualized, FixedWorld };

inline GeometryProvider geometry_provider(FrameOptions const& options) {
    using enum GeometryProvider;
    if (options.output == Output::PathReference)
        return ExactIndexed;
    if (options.path_mesh_error_m > 0)
        return FixedWorld;
    if (options.mesh_page_budget_kib)
        return options.gpu_geometry && uses_mesh_clusters(options) ? Virtualized : FixedPages;
    if (options.static_mesh_lod_error_pixels > 0)
        return WholeMesh;
    return uses_mesh_clusters(options) ? IndexedClusters : ExactIndexed;
}

struct GeometryRequest {
    GeometryQuality           quality;
    graphics::MemorySubsystem priority_group;
    float                     error_pixels = 0.F;
    float                     error_m = 0.F;

    [[nodiscard]] bool active() const { return quality != GeometryQuality::Inactive; }
    [[nodiscard]] bool yield_detail(graphics::ResidencyPressure const& pressure) const {
        return quality == GeometryQuality::ProjectedError && pressure.yield(priority_group);
    }
};

// A cut describes which representation answers each reader for one placement.
// No page, hierarchy, raster or acceleration layout crosses this boundary.
enum class GeometryCut { Excluded, Source, Selected };
struct GeometryCuts {
    scene::GeometryReaders eligible;
    GeometryCut            camera, shadows, rays;
    bool operator==(GeometryCuts const&) const = default;
    [[nodiscard]] scene::GeometryReaders membership(GeometryCut cut) const {
        if (cut == GeometryCut::Excluded)
            return {false, false, false};
        return {camera == cut, shadows == cut, rays == cut};
    }
    [[nodiscard]] bool uses(GeometryCut cut) const { return camera == cut || shadows == cut || rays == cut; }
};

struct GeometryDemand {
    GeometryProvider provider;
    GeometryRequest  camera, shadows, rays;

    [[nodiscard]] GeometryCuts resolve(scene::GeometryReaders eligible, bool selected_available, bool exact_reorder = false) const {
        auto const choose = [selected_available, exact_reorder](GeometryRequest request, bool allowed) {
            if (!allowed || !request.active())
                return GeometryCut::Excluded;
            if (!selected_available || (request.quality == GeometryQuality::ExactSource && !exact_reorder))
                return GeometryCut::Source;
            return GeometryCut::Selected;
        };
        return {eligible, choose(camera, eligible.camera), choose(shadows, eligible.caster), choose(rays, eligible.rays)};
    }
};

// The planner supplies the active readers. Eligibility still comes from the
// evaluated placement. Projected error only controls the camera's detail.
inline GeometryDemand geometry_demand(FrameOptions const& options, bool shadow_maps, bool ray_scene) {
    using enum GeometryQuality;
    using Group = graphics::MemorySubsystem;
    auto const      provider = geometry_provider(options);
    GeometryRequest camera{ExactSource, Group::MeshPages};
    if (provider == GeometryProvider::FixedWorld)
        camera = {WorldError, Group::MeshPages, 0.F, options.path_mesh_error_m};
    else if (provider != GeometryProvider::ExactIndexed && provider != GeometryProvider::IndexedClusters)
        camera = {ProjectedError, Group::MeshPages, options.static_mesh_lod_error_pixels > 0 ? options.static_mesh_lod_error_pixels : 1.F};
    auto const      fixed = options.match_camera_geometry && options.output != Output::PathReference ? MatchedCamera : ExactSource;
    GeometryRequest rays{ray_scene ? fixed : Inactive, Group::RayTracing};
    if (ray_scene && provider == GeometryProvider::FixedWorld)
        rays = {WorldError, Group::RayTracing, 0.F, options.path_mesh_error_m};
    return {provider, camera, {shadow_maps ? fixed : Inactive, Group::Shadows}, rays};
}
} // namespace tajs::renderer
