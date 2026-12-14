#include "engine/core/tasks.h"
#include "engine/platform/parallel_files.h"
#include "tests/support/environment.h"
#include "engine/core/frame_worker.h"
#include "engine/platform/window_worker.h"

#include <future>
#include <thread>

namespace {
using tajs::core::FrameWorker;
void collect(FrameWorker& worker) {
    while (!worker.poll())
        std::this_thread::yield();
}
}

TEST(CoreFrameWorker, StalledRenderDoesNotBlockInputOrSimulation) {
    std::promise<void> release;
    auto               gate = release.get_future();
    std::promise<void> started;
    auto               entered = started.get_future();
    FrameWorker        simulation("Test simulation"), render("Test render");
    int                revision = 0, displayed = 0;
    std::thread::id    simulation_id, render_id;
    render.submit([&, snapshot = revision] {
        render_id = std::this_thread::get_id();
        started.set_value();
        gate.wait();
        displayed = snapshot;
    });
    entered.wait();
    EXPECT_FALSE(render.poll());
    EXPECT_THROW(render.submit([] {}), std::logic_error);
    for (int tick = 0; tick < 32; ++tick) {
        simulation.submit([&] {
            simulation_id = std::this_thread::get_id();
            ++revision;
        });
        collect(simulation);
    }
    release.set_value();
    collect(render);
    EXPECT_EQ(displayed, 0);
    EXPECT_EQ(revision, 32);
    EXPECT_NE(render_id, simulation_id);
    EXPECT_NE(render_id, std::this_thread::get_id());
    EXPECT_NE(simulation_id, std::this_thread::get_id());
    render.submit([&, snapshot = revision] { displayed = snapshot; });
    collect(render);
    EXPECT_EQ(displayed, 32);
}

TEST(CoreFrameWorker, FailureIsDeliveredOnceAndShutdownDrains) {
    int result = 0;
    {
        FrameWorker worker("Test owner");
        worker.submit([] { throw std::runtime_error("Canceled"); });
        EXPECT_THROW(collect(worker), std::runtime_error);
        worker.submit([&] { result = 42; });
    }
    EXPECT_EQ(result, 42);
}

TEST(CoreFrameWorker, WindowOwnerServicesSentMessagesThroughThreadExit) {
    HWND const target = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    ASSERT_NE(target, nullptr);
    constexpr UINT posted = WM_APP + 1;
    EXPECT_TRUE(PostMessageW(target, posted, 0, 0));
    bool delivered = false;
    {
        tajs::platform::WindowWorker worker("Test window owner");
        worker.submit([&] {
            struct OnExit {
                HWND  window;
                bool& delivered;
                ~OnExit() { delivered = SendMessageTimeoutW(window, WM_NULL, 0, 0, SMTO_BLOCK, 2000, nullptr) != 0; }
            };
            thread_local OnExit cleanup{target, delivered};
        });
        collect(worker);
    }
    EXPECT_TRUE(delivered);
    MSG message{};
    EXPECT_TRUE(PeekMessageW(&message, target, posted, posted, PM_REMOVE));
    DestroyWindow(target);
}

TEST(CoreFrameWorker, NestedFileJobsPublishAfterJoinAndForwardFailure) {
    using namespace tajs::core;
    auto owner = std::this_thread::get_id();
    auto result = async(Priority::Interactive, [owner] {
        if (owner == std::this_thread::get_id())
            throw std::logic_error("Unexpected inline work");
        std::atomic_uint count{};
        tajs::platform::parallel_files(2048, [&](size_t) { ++count; });
        return count.load();
    });
    EXPECT_EQ(result.get(), 2048U);
    auto failure = async(Priority::Background, [] {
        tajs::platform::parallel_files(1024, [](size_t i) {
            if (i == 17)
                throw std::runtime_error("File failure");
        });
    });
    EXPECT_THROW(failure.get(), std::runtime_error);
}

TEST(CoreFrameWorker, SaturationRejectsBackgroundWithoutBlockingSimulationAdmission) {
    using namespace tajs::core;
    std::promise<void> release;
    auto               gate = release.get_future().share();
    auto               before = task_stats();
    unsigned           accepted = 0;
    for (; accepted < 1024; ++accepted) {
        if (!try_schedule(Priority::Background, [gate]() noexcept { gate.wait(); }))
            break;
    }
    bool const admitted = try_schedule(Priority::Simulation, []() noexcept {});
    release.set_value();
    EXPECT_TRUE(admitted);
    EXPECT_GT(accepted, 0U);
    EXPECT_LE(accepted, 512U);
    EXPECT_GT(task_stats().rejected, before.rejected);
    auto const until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (task_stats().outstanding && std::chrono::steady_clock::now() < until)
        std::this_thread::yield();
    EXPECT_EQ(task_stats().outstanding, 0U);
}
