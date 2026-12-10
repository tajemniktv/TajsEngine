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

TEST(RendererDeferredPipelinesGpu, SwitchCancelAndRetry) {
    test::TestDirectory const directory;
    auto const                shaders = test::shader_assets();
    for (auto const& entry : std::filesystem::directory_iterator(shaders)) {
        auto const filename = entry.path().filename();
        if (entry.is_regular_file() && entry.path().extension() == L".dxil" && !filename.native().starts_with(L"MaterialPreview"))
            std::filesystem::copy_file(entry, directory.path() / filename);
    }

    graphics::Device device(test::use_warp(), test::validation());
    auto             worker = std::make_shared<renderer::FramePipelineWorker>();
    auto             resources = std::make_shared<renderer::RenderResources>(device, worker);
    auto             original = std::make_unique<renderer::Renderer>(device, directory.path(), resources);
    auto             world = test::world();
    world.sections.push_back(test::section(1));
    auto const camera = world.camera;
    static_cast<void>(original->set_world(world, false));

    std::promise<void> release;
    // Keep pipeline work queued through the Pending assertions. On failure,
    // destroying the promise wakes the worker before its owning locals unwind.
    worker->enqueue({}, [blocked = release.get_future()] { blocked.wait(); });
    renderer::FrameOptions const material{.output = renderer::Output::BaseColor};
    renderer::FrameOptions const lighting{};
    EXPECT_EQ(original->poll_pipelines(camera, material).state, PipelineState::Pending);
    EXPECT_EQ(original->poll_pipelines(camera, lighting).state, PipelineState::Pending);
    original.reset();

    renderer::Renderer replacement(device, directory.path(), resources);
    static_cast<void>(replacement.set_world(world, false));
    replacement.resize(64, 48);
    EXPECT_EQ(replacement.poll_pipelines(camera, lighting).state, PipelineState::Pending);
    release.set_value();
    auto const initial = wait_for_pipeline(replacement, camera, lighting);
    ASSERT_EQ(initial.state, PipelineState::Ready) << initial.detail;
    replacement.draw(camera, lighting);
    auto const image = replacement.capture();

    auto const failure = wait_for_pipeline(replacement, camera, material);
    ASSERT_EQ(failure.state, PipelineState::Failed);
    EXPECT_NE(failure.detail.find("MaterialPreview"), std::string_view::npos);
    EXPECT_EQ(replacement.poll_pipelines(camera, lighting).state, PipelineState::Ready);
    EXPECT_EQ(replacement.capture(), image);

    for (auto const& entry : std::filesystem::directory_iterator(shaders)) {
        auto const filename = entry.path().filename();
        if (filename.native().starts_with(L"MaterialPreview"))
            std::filesystem::copy_file(entry, directory.path() / filename);
    }
    replacement.retry_pipelines();
    auto const retried = wait_for_pipeline(replacement, camera, material);
    ASSERT_EQ(retried.state, PipelineState::Ready) << retried.detail;
    replacement.draw(camera, material);
    EXPECT_EQ(replacement.frame_plan().effective.output, material.output);
}
