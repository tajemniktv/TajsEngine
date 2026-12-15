#pragma once

#include "engine/renderer/frame/frame_plan.h"

#include <array>

namespace tajs::test {

// Exercise both opaque raster implementations independently of the project default.
// Software visibility does not consume the retained raster setting.
struct PrimaryCase {
    scene::PrimaryVisibility primary_visibility;
    scene::OpaqueShading     opaque_shading;
    char const*              label;

    void apply(renderer::FrameOptions& frame) const {
        frame.primary_visibility = primary_visibility;
        frame.opaque_shading = opaque_shading;
    }

    [[nodiscard]] bool matches(renderer::FramePlan const& plan) const {
        using renderer::FrameProvider;
        if (primary_visibility == scene::PrimaryVisibility::SoftwareRay)
            return plan.primary.effective == FrameProvider::SoftwarePrimary;
        auto const expected = opaque_shading == scene::OpaqueShading::ForwardControl ? FrameProvider::ForwardSurfaces
                                                                                     : FrameProvider::VisibilityBufferSurfaces;
        return plan.primary.effective == FrameProvider::HardwareRaster && plan.opaque_shading.effective == expected;
    }
};

inline constexpr PrimaryCase forward_control{scene::PrimaryVisibility::Raster, scene::OpaqueShading::ForwardControl,
                                             "raster forward control"};
inline constexpr PrimaryCase visibility_buffer{scene::PrimaryVisibility::Raster, scene::OpaqueShading::VisibilityBuffer,
                                               "raster visibility buffer"};
inline constexpr PrimaryCase software_primary{scene::PrimaryVisibility::SoftwareRay, scene::OpaqueShading::VisibilityBuffer,
                                              "software rays"};
inline constexpr std::array  primary_cases{forward_control, visibility_buffer, software_primary};

} // namespace tajs::test
