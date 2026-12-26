#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include <chrono>
#include <filesystem>
#include <future>
#include <memory>
#include <string_view>
#include <thread>

namespace {
using namespace tajs;
using namespace std::chrono_literals;
using PipelineState = renderer::PipelinePreparation::State;

renderer::PipelinePreparation wait_for_pipeline(renderer::Renderer& view, scene::Camera const& camera,
                                                renderer::FrameOptions const& options) {
    auto const deadline = std::chrono::steady_clock::now() + 15s;
    do {
        auto const preparation = view.poll_pipelines(camera, options);
        if (preparation.state != PipelineState::Pending)
            return preparation;
        std::this_thread::sleep_for(2ms);
    } while (std::chrono::steady_clock::now() < deadline);
    return {PipelineState::Pending, "Timed out waiting for the pipeline worker"};
}
} // namespace

TEST(RendererDeferredPipelinesCpu, DestructionDiscardsQueuedWorkAndJoinsActiveWork) {
    auto               worker = std::make_unique<renderer::FramePipelineWorker>();
    std::promise<void> entered, release;
    auto               active = entered.get_future();
    worker->enqueue({}, [gate = release.get_future(), entered = std::move(entered)]() mutable noexcept {
        entered.set_value();
        gate.wait();
    });
    ASSERT_EQ(active.wait_for(5s), std::future_status::ready);
    std::promise<void> queued;
    auto               discarded = queued.get_future();
    worker->enqueue({}, [signal = std::move(queued)]() mutable noexcept { signal.set_value(); });
    auto shutdown = std::async(std::launch::async, [owner = std::move(worker)]() mutable { owner.reset(); });
    // Broken promise proves the queue was cleared while the active job still held the worker.
    auto const status = discarded.wait_for(5s);
    auto const joining = shutdown.wait_for(0s);
    release.set_value();
    shutdown.get();
    ASSERT_EQ(status, std::future_status::ready);
    EXPECT_THROW(discarded.get(), std::future_error);
    EXPECT_EQ(joining, std::future_status::timeout);
}

TEST(RendererDeferredPipelinesGpu, SwitchCancelAndRetry) {
    test::TestDirectory const directory;
    auto const                shaders = test::shader_assets();
    for (auto const& entry : std::filesystem::directory_iterator(shaders)) {
        auto const filename = entry.path().filename();
        if (entry.is_regular_file() && entry.path().extension() == L".dxil" && !filename.native().starts_with(L"VisibilityMaterial"))
            std::filesystem::copy_file(entry, directory.path() / filename);
    }

    graphics::Device device(test::validation());
    auto             worker = std::make_shared<renderer::FramePipelineWorker>();
    auto             resources = std::make_shared<renderer::RenderResources>(device, worker);
    auto             original = std::make_unique<renderer::Renderer>(device, directory.path(), resources);
    auto             world = test::world();
    world.sections.push_back(test::section(1));
    auto const camera = world.camera;
    static_cast<void>(test::publish(*original, world, false));

    std::promise<void> release;
    // Keep pipeline work queued through the Pending assertions. On failure,
    // destroying the promise wakes the worker before its owning locals unwind.
    worker->enqueue({}, [blocked = release.get_future()]() noexcept { blocked.wait(); });
    renderer::FrameOptions const material{.output = renderer::Output::BaseColor, .gpu_frustum_culling = false};
    renderer::FrameOptions const lighting{.gpu_frustum_culling = false, .gpu_shadow_culling = false};
    EXPECT_EQ(original->poll_pipelines(camera, material).state, PipelineState::Pending);
    EXPECT_EQ(original->poll_pipelines(camera, lighting).state, PipelineState::Pending);
    original.reset();

    renderer::Renderer replacement(device, directory.path(), resources);
    static_cast<void>(test::publish(replacement, world, false));
    replacement.resize(64, 48);
    EXPECT_EQ(replacement.poll_pipelines(camera, lighting).state, PipelineState::Pending);
    release.set_value();
    auto const initial = wait_for_pipeline(replacement, camera, lighting);
    ASSERT_EQ(initial.state, PipelineState::Ready) << initial.detail;
    replacement.draw(camera, lighting);
    auto const image = replacement.capture();

    auto const failure = wait_for_pipeline(replacement, camera, material);
    ASSERT_EQ(failure.state, PipelineState::Failed);
    EXPECT_NE(failure.detail.find("VisibilityMaterial"), std::string_view::npos);
    EXPECT_EQ(replacement.poll_pipelines(camera, lighting).state, PipelineState::Ready);
    EXPECT_EQ(replacement.capture(), image);

    for (auto const& entry : std::filesystem::directory_iterator(shaders)) {
        auto const filename = entry.path().filename();
        if (filename.native().starts_with(L"VisibilityMaterial"))
            std::filesystem::copy_file(entry, directory.path() / filename);
    }
    replacement.retry_pipelines();
    auto const retried = wait_for_pipeline(replacement, camera, material);
    ASSERT_EQ(retried.state, PipelineState::Ready) << retried.detail;
    replacement.draw(camera, material);
    EXPECT_EQ(replacement.frame_plan().effective.output, material.output);

    // The first view cached its shadows without compiling a culling pipeline.
    // Moving the camera invalidates cascades during admission. Ready must
    // cover the resulting shadow-only culling work before recording begins.
    auto moved = camera;
    moved.position.x += 30.F;
    auto shadows = lighting;
    shadows.gpu_shadow_culling = true;
    replacement.prepare(moved, shadows);
    auto const preflight = wait_for_pipeline(replacement, moved, shadows);
    ASSERT_EQ(preflight.state, PipelineState::Ready) << preflight.detail;
    static_cast<void>(device.begin());
    replacement.record(moved, shadows);
    device.submit(true);
    EXPECT_TRUE(replacement.frame_plan().executes(renderer::Stage::Shadow));
    EXPECT_TRUE(replacement.frame_plan().executes(renderer::Stage::ShadowCulling));
}
