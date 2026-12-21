#include "tests/support/gpu_gate.h"

#include <memory>

namespace {
using namespace tajs;

// DESIGN.md, Recording, submission and retirement. Each caller drops its
// last reference immediately. Only the recording can keep its inputs alive.
TEST(GraphicsRecordingLifetimeGpu, TwoIndependentInputsSurviveUntilSubmissionCompletes) {
    graphics::Device   device(test::validation());
    std::weak_ptr<int> first, second;
    test::run_with_gpu_held(device, [&] {
        device.begin();
        auto a = std::make_shared<int>(1);
        auto b = std::make_shared<int>(2);
        first = a;
        second = b;
        device.retain_recording_owner(std::move(a));
        device.retain_recording_owner(std::move(b));
        device.submit(false);
        device.collect_diagnostics();
        ASSERT_FALSE(device.submission_complete(device.last_submission()));
        EXPECT_FALSE(first.expired());
        EXPECT_FALSE(second.expired());
    });
    device.wait_idle();
    EXPECT_TRUE(first.expired());
    EXPECT_TRUE(second.expired());
}

TEST(GraphicsRecordingLifetimeGpu, DiscardReleasesOnlyInputsExclusiveToTheAbandonedRecording) {
    graphics::Device   device(test::validation());
    std::weak_ptr<int> shared, abandoned;
    test::run_with_gpu_held(device, [&] {
        auto common = std::make_shared<int>(1);
        shared = common;
        device.begin();
        device.retain_recording_owner(common);
        device.submit(false);
        auto const submitted = device.last_submission();

        device.begin();
        auto scratch = std::make_shared<int>(2);
        abandoned = scratch;
        device.retain_recording_owner(std::move(common));
        device.retain_recording_owner(std::move(scratch));
        EXPECT_FALSE(abandoned.expired());
        device.cancel_recording();
        ASSERT_FALSE(device.submission_complete(submitted));
        EXPECT_TRUE(abandoned.expired());
        EXPECT_FALSE(shared.expired());
    });
    device.wait_idle();
    EXPECT_TRUE(shared.expired());
}
} // namespace
