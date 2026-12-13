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
