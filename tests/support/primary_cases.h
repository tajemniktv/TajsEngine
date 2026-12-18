#pragma once

#include "engine/renderer/frame/frame_plan.h"

#include <array>

namespace tajs::test {

struct PrimaryCase {
    scene::PrimaryVisibility primary_visibility;
    char const*              label;

    void apply(renderer::FrameOptions& frame) const { frame.primary_visibility = primary_visibility; }

    [[nodiscard]] bool matches(renderer::FramePlan const& plan) const {
        using renderer::FrameProvider;
        if (primary_visibility == scene::PrimaryVisibility::SoftwareRay)
            return plan.primary.effective == FrameProvider::SoftwarePrimary;
        return plan.primary.effective == FrameProvider::HardwareRaster && plan.effective.visibility_buffer();
    }
};

inline constexpr PrimaryCase visibility_buffer{scene::PrimaryVisibility::Raster, "raster visibility buffer"};
inline constexpr PrimaryCase software_primary{scene::PrimaryVisibility::SoftwareRay, "software rays"};
inline constexpr std::array  primary_cases{visibility_buffer, software_primary};

} // namespace tajs::test
