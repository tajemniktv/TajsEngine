#pragma once
#include "engine/renderer/diagnostics/completed_frame.h"
#include "engine/core/image_pixels.h"

#include <gtest/gtest.h>
#include <cmath>

namespace tajs::test {
// For single-sample, scene-linear observations with atmosphere and
// reconstruction off. An empty set of contributions must stay black.
inline bool matches_radiance(double actual, double expected) {
    return std::abs(actual - expected) <= (expected == 0 ? 0 : .002 * std::abs(expected) + 1e-6);
}
inline void check_path_sample(renderer::CompletedRenderFrame const& frame, core::LinearImage const& image,
                              renderer::TransportTerm only = renderer::TransportTerm::Count) {
    ASSERT_TRUE(frame.path_inspection);
    ASSERT_EQ(frame.path_samples_total, 1U);
    ASSERT_EQ(frame.path_samples_generated, 1U);
    auto const& sample = *frame.path_inspection;
    ASSERT_EQ(sample.sample, 0U);
    ASSERT_TRUE(frame.plan.effective.path_pixel);
    ASSERT_EQ(sample.pixel, *frame.plan.effective.path_pixel);
    auto const offset = (sample.pixel[0] + sample.pixel[1] * frame.render_width) * 4U;
    for (unsigned c = 0; c < 3; ++c) {
        SCOPED_TRACE(c);
        double sum = 0;
        for (unsigned i = 0; i < sample.contributions.size(); ++i) {
            double const value = sample.contributions[i][c];
            EXPECT_TRUE(std::isfinite(value));
            if ((only != renderer::TransportTerm::Count && static_cast<unsigned>(only) != i) ||
                !(renderer::transport_terms(frame.plan.effective) & (1U << i)))
                EXPECT_EQ(value, 0) << renderer::transport_names[i];
            sum += value;
        }
        EXPECT_PRED2(matches_radiance, sum, sample.radiance[c]);
        EXPECT_PRED2(matches_radiance, sample.radiance[c], image.pixels.at(offset + c));
    }
}
} // namespace tajs::test
