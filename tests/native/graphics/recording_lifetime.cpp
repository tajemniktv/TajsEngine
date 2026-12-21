#include "tests/support/gpu_gate.h"
#include "engine/graphics/diagnostics/device_removed.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/resources/resource.h"

#include <memory>
#include <vector>

namespace {
using namespace tajs;

TEST(GraphicsRecordingLifetimeGpu, ResidencyTargetsProtectHigherPriorityGrowthAndBoundRequiredReplacements) {
    using namespace graphics;
    Device     device(test::validation());
    auto const before = device.gpu_memory_snapshot();
    struct Restore {
        Device&         device;
        ResidencyPolicy policy;
        ~Restore() { device.set_residency_policy(policy); }
    } restore{device, before.residency.policy};
    auto const desc = D3D12_RESOURCE_DESC{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                          .Alignment = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT,
                                          .Width = 512,
                                          .Height = 512,
                                          .DepthOrArraySize = 1,
                                          .MipLevels = 1,
                                          .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
                                          .SampleDesc = {1, 0},
                                          .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                          .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    auto const bytes = device.native().GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
    ASSERT_GE(bytes, 512U * 512U * 4U);
    auto allocate = [&](MemorySubsystem group) {
        return create_optional_resource(device, desc, D3D12_RESOURCE_STATE_COMMON, L"Optional color", group);
    };
    auto required = [&] {
        return create_gpu_resource(device.native(), desc, D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON, nullptr, L"Required color",
                                   MemorySubsystem::FrameTargets, "Required color");
    };
    ResidencyPolicy policy;
    auto&           targets = policy.budgets[static_cast<size_t>(MemorySubsystem::FrameTargets)];
    auto&           shadows = policy.budgets[static_cast<size_t>(MemorySubsystem::Shadows)];
    auto const      initial = before.subsystem(MemorySubsystem::FrameTargets).allocated_bytes;
    targets = {.soft_bytes = initial + bytes, .hard_bytes = initial + 2 * bytes, .priority = 1};
    shadows = {.soft_bytes = before.subsystem(MemorySubsystem::Shadows).allocated_bytes + bytes, .priority = 2};
    policy.backing_limit_bytes = before.backing_bytes + 2 * bytes;
    device.set_residency_policy(policy);
    auto first = allocate(MemorySubsystem::FrameTargets);
    ASSERT_TRUE(first);
    EXPECT_FALSE(allocate(MemorySubsystem::FrameTargets)) << "Leave the last range for higher priority shadows";
    EXPECT_TRUE(allocate(MemorySubsystem::Shadows));
    // A soft target is borrowable. Swapping priorities changes the winner
    // without changing a byte of either budget.
    targets.priority = 3;
    device.set_residency_policy(policy);
    auto second = allocate(MemorySubsystem::FrameTargets);
    ASSERT_TRUE(second);
    policy.backing_limit_bytes += bytes;
    device.set_residency_policy(policy);
    EXPECT_THROW(required(), GpuResourceOutOfMemory);
    EXPECT_FALSE(allocate(MemorySubsystem::FrameTargets));
    EXPECT_TRUE(allocate(MemorySubsystem::Shadows));
    first.Reset();
    EXPECT_TRUE(required());
    // A lower ceiling cannot revoke the surviving range or permit more.
    targets.hard_bytes = initial;
    device.set_residency_policy(policy);
    EXPECT_EQ(device.gpu_memory_snapshot().subsystem(MemorySubsystem::FrameTargets).allocated_bytes, initial + bytes);
    EXPECT_THROW(required(), GpuResourceOutOfMemory);
    EXPECT_EQ(second->GetDesc().Width, desc.Width);
}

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

void verify_device_loss(graphics::DeviceLossPoint const point) {
    if (test::execute_in_fresh_process()) {
        return;
    }

    std::vector<graphics::SubmissionSnapshot> observations;
    std::weak_ptr<int>                        retained;
    std::uint64_t                             removed_queue = 0;
    {
        graphics::Device device(test::validation());
        removed_queue = device.diagnostics_queue_id();
        device.begin();
        auto owner = std::make_shared<int>(17);
        retained = owner;
        device.retain_recording_owner(std::move(owner));
        device.observe_recording([&](auto const& snapshot) { observations.push_back(snapshot); });
        auto const recording_id = device.recording_snapshot().recording_id;

        graphics::inject_device_loss_for_test(device.native(), point);
        EXPECT_THROW(device.submit(false), graphics::DeviceRemovedError);
        auto const reason = device.native().GetDeviceRemovedReason();
        EXPECT_TRUE(FAILED(reason));
        EXPECT_FALSE(device.is_recording());
        EXPECT_FALSE(retained.expired());
        ASSERT_EQ(observations.size(), 1U);
        auto const& lost = observations.front();
        EXPECT_EQ(lost.recording_id, recording_id);
        EXPECT_EQ(lost.phase, graphics::SubmissionPhase::Lost);
        EXPECT_EQ(lost.error, graphics::SubmissionError::DeviceLost);
        EXPECT_EQ(lost.error_code, reason);
        EXPECT_EQ(lost.executed(), point == graphics::DeviceLossPoint::AfterExecute);
        EXPECT_EQ(lost.fence_value, 0U);
        EXPECT_THROW(static_cast<void>(device.submission_complete(0)), graphics::DeviceRemovedError);
        EXPECT_THROW(device.begin(), graphics::DeviceRemovedError);
        EXPECT_EQ(observations.size(), 1U);
        EXPECT_FALSE(retained.expired());
    }
    EXPECT_EQ(observations.size(), 1U);
    EXPECT_TRUE(retained.expired());

    graphics::Device replacement(test::validation());
    EXPECT_NE(replacement.diagnostics_queue_id(), removed_queue);
    replacement.begin();
    replacement.submit();
    EXPECT_TRUE(replacement.last_submission_snapshot().complete());
}

TEST(GraphicsRecordingLifetimeGpu, LossBeforeExecuteQuarantinesRecording) { verify_device_loss(graphics::DeviceLossPoint::BeforeExecute); }

TEST(GraphicsRecordingLifetimeGpu, LossAfterExecuteQuarantinesUnfencedSubmission) {
    verify_device_loss(graphics::DeviceLossPoint::AfterExecute);
}
} // namespace
