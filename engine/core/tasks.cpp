#include "engine/core/tasks.h"
#include "engine/core/diagnostics/diagnostics.h"
#include <TaskScheduler.h>
#include <algorithm>
#include <condition_variable>
#include <list>
#include <thread>
#include <vector>

namespace tajs::core {
namespace {
std::atomic_uint64_t              outstanding{}, active_count{}, completed{}, rejected{};
thread_local enki::TaskScheduler* current = nullptr;
struct Task final : enki::ITaskSet {
    explicit Task(Priority priority, std::move_only_function<void() noexcept> work) : execute(std::move(work)) {
        m_Priority = static_cast<enki::TaskPriority>(priority);
    }
    void ExecuteRange(enki::TaskSetPartition, uint32_t) override {
        current = scheduler;
        auto work = std::move(execute);
        work();
    }
    enki::TaskScheduler*                     scheduler{};
    std::move_only_function<void() noexcept> execute;
};

// Only the dispatcher submits root sets. enkiTS can run work inline on
// pipe overflow, which must never happen on a window or render thread.
class Scheduler {
public:
    bool submit(Priority priority, std::move_only_function<void() noexcept> work) {
        {
            std::scoped_lock lock(mutex_);
            if (stopping_ || outstanding >= (priority == Priority::Simulation ? 4096U : 512U)) {
                ++rejected;
                return false;
            }
            if (!dispatcher_.joinable())
                dispatcher_ = std::jthread([this] { run(); });
            pending_.emplace_back(priority, [work = std::move(work)]() mutable noexcept {
                ++active_count;
                work();
                work = nullptr;
                --active_count;
                ++completed;
                --outstanding;
            });
            ++outstanding;
        }
        wake_.notify_one();
        return true;
    }
    ~Scheduler() { shutdown(); }
    void shutdown() noexcept {
        {
            std::scoped_lock lock(mutex_);
            stopping_ = true;
        }
        wake_.notify_one();
        if (dispatcher_.joinable())
            dispatcher_.join();
    }

private:
    void run() {
        diagnostics::name_thread("Task dispatcher");
        enki::TaskScheduler       pool;
        enki::TaskSchedulerConfig config;
        config.numTaskThreadsToCreate = std::clamp(std::thread::hardware_concurrency() / 2, 3U, 8U) - 1;
        config.profilerCallbacks.threadStart = [](uint32_t) { diagnostics::name_thread("Engine worker"); };
        pool.Initialize(config);
        std::list<Task> active;
        std::list<Task> incoming;
        for (;;) {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return stopping_ || !pending_.empty(); });
            if (pending_.empty())
                break;
            incoming.splice(incoming.end(), pending_);
            lock.unlock();
            active.remove_if([](Task const& task) { return task.GetIsComplete(); });
            // A burst of asset reads must not delay simulation submissions.
            incoming.sort([](Task const& a, Task const& b) { return a.m_Priority < b.m_Priority; });
            for (auto& task : incoming) {
                task.scheduler = &pool;
                pool.AddTaskSetToPipe(&task);
            }
            active.splice(active.end(), incoming);
        }
        pool.WaitforAllAndShutdown();
    }
    std::mutex              mutex_;
    std::condition_variable wake_;
    std::list<Task>         pending_;
    bool                    stopping_{};
    std::jthread            dispatcher_;
};
Scheduler& scheduler() {
    // Even late enkiTS thread-start callbacks report to this recorder.
    // Construct it before the scheduler so static teardown joins first.
    static Scheduler instance = (static_cast<void>(diagnostics::recorder()), Scheduler{});
    return instance;
}
}

void drain_tasks() noexcept { scheduler().shutdown(); }

TaskStats task_stats() noexcept { return {outstanding.load(), active_count.load(), completed.load(), rejected.load()}; }

bool try_schedule(Priority priority, std::move_only_function<void() noexcept> work) {
    return scheduler().submit(priority, std::move(work));
}

void parallel_invoke(unsigned count, std::function<void()> const& work) {
    if (count <= 1) {
        if (count)
            work();
        return;
    }
    std::exception_ptr error;
    std::mutex         mutex;
    auto               run = [&] noexcept {
        try {
            work();
        } catch (...) {
            std::scoped_lock lock(mutex);
            if (!error)
                error = std::current_exception();
        }
    };
    if (current) {
        enki::TaskSet group(count, [&, scheduler = current](enki::TaskSetPartition range, uint32_t) {
            current = scheduler;
            for (auto i = range.start; i < range.end; ++i)
                run();
        });
        group.m_Priority = enki::TASK_PRIORITY_HIGH;
        current->AddTaskSetToPipe(&group);
        current->WaitforTask(&group, enki::TASK_PRIORITY_HIGH);
    } else {
        std::vector<std::future<void>> tasks;
        tasks.reserve(count - 1);
        try {
            for (unsigned i = 1; i < count; ++i)
                tasks.push_back(async(Priority::Interactive, run));
            run();
        } catch (...) {
            for (auto& t : tasks)
                t.wait();
            throw;
        }
        for (auto& t : tasks)
            t.get();
    }
    if (error)
        std::rethrow_exception(error);
}
}
