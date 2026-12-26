#include "engine/core/tasks.h"
#include "engine/core/diagnostics/diagnostics.h"
#include <TaskScheduler.h>
#include <algorithm>
#include <condition_variable>
#include <array>
#include <list>
#include <thread>
#include <memory>
#include <atomic>

namespace tajs::core {
namespace {
thread_local enki::TaskScheduler* current = nullptr;
thread_local Priority             executing = Priority::Interactive;

// Keep nested joins above unrelated consumer roots. An interactive root
// may depend on the very cache entry being built by a background fork.
constexpr std::array root_priority{enki::TASK_PRIORITY_HIGH, enki::TASK_PRIORITY_MED_LO, enki::TASK_PRIORITY_LOW};
constexpr std::array child_priority{enki::TASK_PRIORITY_HIGH, enki::TASK_PRIORITY_MED_HI, enki::TASK_PRIORITY_MED};
constexpr unsigned index(Priority priority) { return static_cast<unsigned>(priority); }
struct Scope {
    enki::TaskScheduler* previous = current;
    Priority             parent = executing;
    Scope(enki::TaskScheduler* pool, Priority priority) {
        current = pool;
        executing = priority;
    }
    ~Scope() {
        current = previous;
        executing = parent;
    }
};
struct Task final : enki::ITaskSet {
    Task(Priority p, std::move_only_function<void() noexcept> work) : priority(p), execute(std::move(work)) {
        m_Priority = root_priority[index(p)];
    }
    void ExecuteRange(enki::TaskSetPartition, uint32_t) override {
        Scope scope(pool, priority);
        auto  work = std::move(execute);
        work();
    }
    Priority                                 priority;
    enki::TaskScheduler*                     pool{};
    std::move_only_function<void() noexcept> execute;
};

// Bound work released to enkiTS as well as work waiting for admission.
// Leave a worker for simulation and a second one for interactive bursts.
// The dispatcher is never counted as a worker or used by an owner to join.
class Scheduler {
    using Queue = std::list<Task>;
    std::array<Queue, 3>    pending_;
    std::mutex              mutex_;
    std::condition_variable wake_;
    bool                    stopping_{};
    unsigned                permits_{};
    unsigned                background_roots_{};
    bool                    background_turn_{};
    std::uint64_t           outstanding_{}, completed_{}, rejected_{};
    std::atomic_uint        active_{};
    std::jthread            dispatcher_;
    unsigned available(unsigned lane) const {
        auto limit = worker_count() - lane;
        return permits_ < limit ? limit - permits_ : 0;
    }
    unsigned next() const {
        // A steady interactive backlog can return just one shared permit at
        // a time. Give the first background root a turn on that permit.
        // Further background work must leave room for interactive arrivals.
        if (pending_[index(Priority::Simulation)].empty() && background_turn_ && !background_roots_ &&
            !pending_[index(Priority::Background)].empty() && available(index(Priority::Interactive)))
            return index(Priority::Background);
        for (unsigned lane = 0; lane < pending_.size(); ++lane)
            if (!pending_[lane].empty() && available(lane))
                return lane;
        return static_cast<unsigned>(pending_.size());
    }
    void run() {
        diagnostics::name_thread("Task dispatcher");
        enki::TaskScheduler       pool;
        enki::TaskSchedulerConfig config;
        config.numTaskThreadsToCreate = worker_count();
        config.profilerCallbacks.threadStart = [](uint32_t) { diagnostics::name_thread("Engine worker"); };
        pool.Initialize(config);
        Queue active;
        for (;;) {
            std::unique_lock lock(mutex_);
            wake_.wait(lock, [this] { return (stopping_ && !outstanding_) || next() < pending_.size(); });
            if (stopping_ && !outstanding_)
                break;
            auto&      lane = pending_[next()];
            auto const priority = lane.front().priority;
            if (priority == Priority::Background) {
                ++background_roots_;
                background_turn_ = false;
            } else if (priority == Priority::Interactive) {
                background_turn_ = true;
            }
            ++permits_;
            active.splice(active.end(), lane, lane.begin());
            lock.unlock();
            auto& task = active.back();
            task.pool = &pool;
            pool.AddTaskSetToPipe(&task);
            active.remove_if([](Task const& item) { return item.GetIsComplete(); });
        }
        pool.WaitforAllAndShutdown();
    }

public:
    enum class Admission { Accepted, Full, Stopped };
    Admission submit(Priority priority, std::move_only_function<void() noexcept> work) {
        constexpr std::array limits{4096U, 512U, 384U};
        {
            std::scoped_lock lock(mutex_);
            if (stopping_ || outstanding_ >= limits[index(priority)]) {
                ++rejected_;
                return stopping_ ? Admission::Stopped : Admission::Full;
            }
            if (!dispatcher_.joinable())
                dispatcher_ = std::jthread([this] { run(); });
            pending_[index(priority)].emplace_back(priority, [this, priority, work = std::move(work)]() mutable noexcept {
                ++active_;
                work();
                work = nullptr;
                --active_;
                {
                    std::scoped_lock guard(mutex_);
                    if (priority == Priority::Background)
                        --background_roots_;
                    --permits_;
                    --outstanding_;
                    ++completed_;
                }
                wake_.notify_one();
            });
            ++outstanding_;
        }
        wake_.notify_one();
        return Admission::Accepted;
    }
    unsigned reserve(unsigned count) {
        std::scoped_lock lock(mutex_);
        auto             n = std::min(count, available(index(executing)));
        permits_ += n;
        return n;
    }
    void release(unsigned count) {
        {
            std::scoped_lock lock(mutex_);
            permits_ -= count;
        }
        wake_.notify_one();
    }
    TaskStats stats() {
        std::scoped_lock lock(mutex_);
        return {outstanding_,
                active_.load(),
                completed_,
                rejected_,
                worker_count(),
                permits_,
                static_cast<unsigned>(pending_[0].size()),
                static_cast<unsigned>(pending_[1].size()),
                static_cast<unsigned>(pending_[2].size())};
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
};
Scheduler& scheduler() {
    // Even late enkiTS thread-start callbacks report to this recorder.
    // Construct it before the scheduler so static teardown joins first.
    static Scheduler instance = (static_cast<void>(diagnostics::recorder()), Scheduler{});
    return instance;
}
}

void drain_tasks() noexcept { scheduler().shutdown(); }

bool on_task_worker() noexcept { return current != nullptr; }
unsigned worker_count() noexcept {
    static unsigned const count = std::clamp(std::thread::hardware_concurrency() / 2, 3U, 16U);
    return count;
}
Priority current_priority() noexcept { return executing; }
TaskStats task_stats() noexcept { return scheduler().stats(); }

bool try_schedule(Priority priority, std::move_only_function<void() noexcept> work) {
    return scheduler().submit(priority, std::move(work)) == Scheduler::Admission::Accepted;
}

void detail::schedule_or_throw(Priority priority, std::move_only_function<void() noexcept> work) {
    auto const admission = scheduler().submit(priority, std::move(work));
    if (admission != Scheduler::Admission::Accepted)
        throw std::runtime_error(admission == Scheduler::Admission::Stopped ? "Engine task scheduler stopped" : "Engine task queue full");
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
        auto const helpers = scheduler().reserve(count - 1);
        if (!helpers) {
            for (unsigned i = 0; i < count; ++i)
                run();
        } else {
            struct Lease {
                unsigned n;
                ~Lease() { scheduler().release(n); }
            } lease{helpers};
            auto const lanes = helpers + 1;
            enki::TaskSet group(lanes, [&, pool = current, priority = executing](enki::TaskSetPartition range, uint32_t) {
                Scope scope(pool, priority);
                for (auto i = range.start; i < range.end; ++i)
                    for (std::uint64_t j = i; j < count; j += lanes)
                        run();
            });
            group.m_Priority = child_priority[index(executing)];
            current->AddTaskSetToPipe(&group);
            current->WaitforTask(&group, group.m_Priority);
        }
    } else {
        // A queued helper can be behind a root waiting for this owner. Join
        // actual invocations only. Late helpers can touch the ticket counter
        // but cannot reach borrowed state once every ticket has been taken.
        struct Tickets {
            std::atomic_uint64_t next{};
            std::atomic_uint     remaining;
            explicit Tickets(unsigned n) : remaining(n) {}
        };
        auto tickets = std::make_shared<Tickets>(count);
        auto consume = [tickets, count, &run]() noexcept {
            while (tickets->next.fetch_add(1, std::memory_order_relaxed) < count) {
                run();
                if (tickets->remaining.fetch_sub(1) == 1)
                    tickets->remaining.notify_one();
            }
        };
        auto const         helpers = std::min(count - 1, worker_count() - 1);
        std::exception_ptr submission_error;
        try {
            for (unsigned i = 0; i < helpers; ++i)
                if (!try_schedule(Priority::Interactive, consume))
                    break;
        } catch (...) {
            submission_error = std::current_exception();
        }
        consume();
        while (auto n = tickets->remaining.load())
            tickets->remaining.wait(n);
        if (submission_error)
            std::rethrow_exception(submission_error);
    }
    if (error)
        std::rethrow_exception(error);
}
}
