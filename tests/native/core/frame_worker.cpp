#include "engine/core/tasks.h"
#include "engine/platform/parallel_files.h"
#include "tests/support/environment.h"
#include "engine/core/frame_worker.h"
#include "engine/platform/window_worker.h"
#include "engine/platform/message_timer.h"

#include <atomic>
#include <future>
#include <memory>
#include <semaphore>
#include <thread>
#include <vector>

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

TEST(CoreFrameWorker, WindowCompletionWakesAfterPublishingResults) {
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    tajs::platform::WindowWorker worker("Test window owner");
    tajs::platform::MessageTimer timer;
    EXPECT_FALSE(timer.wait_until(Clock::now(), worker.completion_event()));
    worker.submit([] { throw std::runtime_error("Canceled"); });
    ASSERT_EQ(WaitForSingleObject(worker.completion_event(), 2000), WAIT_OBJECT_0);
    EXPECT_FALSE(worker.busy());
    EXPECT_THROW(worker.poll(), std::runtime_error);
    EXPECT_EQ(WaitForSingleObject(worker.completion_event(), 0), WAIT_TIMEOUT);

    // Let the signal become pending before the UI thread arms its timer.
    worker.submit([] {});
    collect(worker);
    auto const deadline = Clock::now() + 2s;
    bool       woke = false;
    while (!woke && Clock::now() < deadline)
        woke = timer.wait_until(deadline, worker.completion_event());
    EXPECT_TRUE(woke);
    EXPECT_EQ(WaitForSingleObject(worker.completion_event(), 0), WAIT_TIMEOUT);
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
    // Direct external-caller dispatch as well as nested engine-worker dispatch
    // must propagate the exact thrown exception rather than losing or wrapping it.
    try {
        tajs::platform::parallel_files(256, [](size_t index) {
            if (index == 42)
                throw std::runtime_error("staging failed");
        });
        FAIL() << "Expected parallel_files to rethrow the worker exception";
    } catch (std::runtime_error const& error) {
        EXPECT_NE(std::string_view(error.what()).find("staging failed"), std::string_view::npos) << error.what();
    }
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
    try {
        failure.get();
        FAIL() << "Expected nested parallel_files failure to reach the future";
    } catch (std::runtime_error const& error) {
        EXPECT_NE(std::string_view(error.what()).find("File failure"), std::string_view::npos) << error.what();
    }
}

namespace {
template <class T>
concept AsyncResult = requires(T (*work)()) { tajs::core::async(tajs::core::Priority::Interactive, work); };
static_assert(AsyncResult<void> && AsyncResult<int> && AsyncResult<std::unique_ptr<int>>);
static_assert(!AsyncResult<int&> && !AsyncResult<int const&> && !AsyncResult<int&&>);

struct CaptureGate {
    std::promise<void>       entered;
    std::shared_future<void> release;
    ~CaptureGate() {
        entered.set_value();
        if (tajs::core::on_task_worker())
            release.wait();
    }
};

template <class Work> auto check_release(Work work) {
    std::promise<void> release;
    auto               gate = std::make_unique<CaptureGate>();
    gate->release = release.get_future().share();
    auto entered = gate->entered.get_future();
    auto result = tajs::core::async(tajs::core::Priority::Interactive, [gate = std::move(gate), work] { return work(); });
    // The executing capture is still alive inside its destructor.
    EXPECT_EQ(entered.wait_for(std::chrono::seconds(5)), std::future_status::ready);
    EXPECT_EQ(result.wait_for(std::chrono::seconds(0)), std::future_status::timeout);
    release.set_value();
    return result;
}
}

TEST(CoreFrameWorker, AsyncReleasesCapturesBeforeSignalingFuture) {
    struct Qualified {
        double operator()() & { return 3.75; }
        int operator()() && { return 9; }
    };
    auto qualified = tajs::core::async(tajs::core::Priority::Interactive, Qualified{});
    static_assert(std::same_as<decltype(qualified), std::future<double>>);
    EXPECT_DOUBLE_EQ(qualified.get(), 3.75);
    EXPECT_EQ(check_release([] { return 42; }).get(), 42);
    auto value = check_release([] { return std::make_unique<int>(17); }).get();
    ASSERT_NE(value, nullptr);
    EXPECT_EQ(*value, 17);
    EXPECT_NO_THROW(check_release([] {}).get());
    auto failure = check_release([]() -> int { throw std::logic_error("boom"); });
    EXPECT_THROW(failure.get(), std::logic_error);
}

TEST(CoreFrameWorker, ShutdownDrainsAbandonedWorkAndRejectsLateSubmissions) {
    if (tajs::test::execute_in_fresh_process())
        return;
    using namespace tajs::core;
    std::promise<void> release;
    std::atomic_bool   finished{};
    auto               abandoned = async(Priority::Background, [gate = release.get_future(), &finished] {
        gate.wait();
        finished = true;
    });
    abandoned = {};
    EXPECT_FALSE(finished.load());
    release.set_value();
    drain_tasks();
    EXPECT_TRUE(finished.load());
    EXPECT_EQ(task_stats().outstanding, 0U);
    EXPECT_FALSE(try_schedule(Priority::Simulation, []() noexcept {}));
    try {
        static_cast<void>(async(Priority::Interactive, [] {}));
        FAIL() << "Accepted work after shutdown";
    } catch (std::runtime_error const& error) {
        EXPECT_STREQ(error.what(), "Engine task scheduler stopped");
    }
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
    auto input = std::make_shared<int>(17);
    auto observed = std::weak_ptr(input);
    auto ran = std::make_shared<std::atomic_bool>(false);
    try {
        static_cast<void>(async(Priority::Background, [input = std::move(input), ran] { *ran = true; }));
        ADD_FAILURE() << "Accepted work on a saturated queue";
    } catch (std::runtime_error const& error) {
        EXPECT_STREQ(error.what(), "Engine task queue full");
    }
    EXPECT_TRUE(observed.expired());
    auto urgent = async(Priority::Simulation, [] { return current_priority(); });
    auto interactive = async(Priority::Interactive, [] { return current_priority(); });
    auto simulation_status = urgent.wait_for(std::chrono::seconds(2));
    auto interactive_status = interactive.wait_for(std::chrono::seconds(2));
    auto loaded = task_stats();
    release.set_value();
    EXPECT_EQ(simulation_status, std::future_status::ready);
    EXPECT_EQ(interactive_status, std::future_status::ready);
    EXPECT_EQ(urgent.get(), Priority::Simulation);
    EXPECT_EQ(interactive.get(), Priority::Interactive);
    EXPECT_LE(loaded.reserved, loaded.workers);
    EXPECT_GT(loaded.waiting_background, 0U);
    EXPECT_GT(accepted, 0U);
    EXPECT_LE(accepted, 512U);
    EXPECT_GT(task_stats().rejected, before.rejected);
    auto const until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (task_stats().outstanding && std::chrono::steady_clock::now() < until)
        std::this_thread::yield();
    EXPECT_EQ(task_stats().outstanding, 0U);
    EXPECT_FALSE(ran->load());
}

// DESIGN.md, Progress under pressure. Release one interactive job at a
// time. A scheduler that requires two simultaneous vacancies never serves
// the background request, even though workers keep finishing real work.
TEST(CoreFrameWorker, AcceptedBackgroundJobRunsBeforeInteractiveBacklogDrains) {
    using namespace tajs::core;
    struct Pressure {
        std::counting_semaphore<512> started{0}, resume{0};
        std::atomic_bool             served{false};
    };
    auto                           pressure = std::make_shared<Pressure>();
    auto const                     capacity = worker_count() - 1;
    auto const                     opportunities = 8 * worker_count();
    auto const                     jobs = capacity + 2 * opportunities;
    std::vector<std::future<void>> interactive;
    struct Release {
        Pressure& pressure;
        unsigned  jobs;
        ~Release() { pressure.resume.release(jobs); }
    };
    std::future<void> background;
    {
        Release cleanup{*pressure, jobs};
        for (unsigned i = 0; i < jobs; ++i)
            interactive.push_back(async(Priority::Interactive, [pressure] {
                pressure->started.release();
                pressure->resume.acquire();
            }));
        for (unsigned i = 0; i < capacity; ++i)
            ASSERT_TRUE(pressure->started.try_acquire_for(std::chrono::seconds(5)));
        background = async(Priority::Background, [pressure] {
            pressure->served = true;
            pressure->started.release();
        });
        for (unsigned i = 0; i < opportunities && !pressure->served; ++i) {
            pressure->resume.release();
            ASSERT_TRUE(pressure->started.try_acquire_for(std::chrono::seconds(5)));
        }
        EXPECT_TRUE(pressure->served.load()) << "No background service across " << opportunities << " interactive completions";
    }
    for (auto& job : interactive)
        job.get();
    background.get();
}

TEST(CoreFrameWorker, NestedWorkInheritsPriorityAcrossSteals) {
    using namespace tajs::core;
    for (auto priority : {Priority::Simulation, Priority::Interactive, Priority::Background}) {
        auto result = async(priority, [priority] {
            std::atomic_uint correct{};
            parallel_invoke(24, [&] {
                parallel_invoke(3, [&] {
                    if (current_priority() == priority)
                        ++correct;
                });
            });
            return correct.load();
        });
        EXPECT_EQ(result.get(), 72U);
    }
}

TEST(CoreFrameWorker, OwnerJoinsCompletedWorkWithAllInteractiveWorkersBlocked) {
    using namespace tajs::core;
    std::promise<void> release;
    auto               gate = release.get_future().share();
    for (unsigned i = 1; i < worker_count(); ++i)
        EXPECT_TRUE(try_schedule(Priority::Interactive, [gate]() noexcept { gate.wait(); }));
    auto owner = std::async(std::launch::async, [] {
        std::atomic_uint ran{};
        parallel_invoke(24, [&] { ++ran; });
        return ran.load();
    });
    auto status = owner.wait_for(std::chrono::seconds(2));
    release.set_value();
    EXPECT_EQ(status, std::future_status::ready);
    EXPECT_EQ(owner.get(), 24U);
}
