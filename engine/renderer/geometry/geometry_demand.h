#pragma once

#include "engine/graphics/memory/residency.h"
#include "engine/scene/render_world.h"

namespace tajs::renderer {
// A request names the device policy that governs its optional work. Required
// source coverage never yields. Sharing a cut creates no second physical charge.
enum class GeometryQuality { Inactive, ExactSource, ProjectedError };
struct GeometryRequest {
    GeometryQuality           quality;
    graphics::MemorySubsystem priority_group;
    float                     error_pixels = 0.F;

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
    GeometryRequest camera, shadows, rays;

    [[nodiscard]] GeometryCuts resolve(scene::GeometryReaders eligible, bool selected_available) const {
        auto const choose = [selected_available](GeometryRequest request, bool allowed) {
            if (!allowed || !request.active())
                return GeometryCut::Excluded;
            if (request.quality == GeometryQuality::ExactSource || !selected_available)
                return GeometryCut::Source;
            return GeometryCut::Selected;
        };
        return {eligible, choose(camera, eligible.camera), choose(shadows, eligible.caster), choose(rays, eligible.rays)};
    }
};

// The planner supplies the active readers. Eligibility still comes from the
// evaluated placement. Projected error only controls the camera's detail.
inline GeometryDemand geometry_demand(float error_pixels, bool shadow_maps, bool ray_scene) {
    using enum GeometryQuality;
    using Group = graphics::MemorySubsystem;
    return {{ProjectedError, Group::MeshPages, error_pixels > 0.F ? error_pixels : 1.F},
            {shadow_maps ? ExactSource : Inactive, Group::Shadows},
            {ray_scene ? ExactSource : Inactive, Group::RayTracing}};
}
} // namespace tajs::renderer
