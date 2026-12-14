#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <exception>
#include <thread>
#include <vector>

namespace tajs::platform {
// Independent file operations only. Join every writer before the caller can
// publish or roll back. The caller participates and handles small batches alone.
template <class Operation> void parallel_files(std::size_t count, Operation const& process) {
    auto const concurrency = std::min<std::size_t>({6, std::thread::hardware_concurrency(), 1 + count / 128});
    if (concurrency <= 1) {
        for (std::size_t i = 0; i < count; ++i) {
            process(i);
        }
        return;
    }

    std::atomic_size_t next{};
    std::atomic_flag   failed{};
    std::exception_ptr error;
    auto const         run = [&] {
        try {
            while (!failed.test(std::memory_order_relaxed)) {
                auto const index = next.fetch_add(1, std::memory_order_relaxed);
                if (index >= count) {
                    return;
                }
                process(index);
            }
        } catch (...) {
            // Only the first failing worker writes error. Joining synchronizes its read.
            if (!failed.test_and_set(std::memory_order_relaxed)) {
                error = std::current_exception();
            }
        }
    };
    {
        std::vector<std::jthread> workers;
        for (std::size_t i = 1; i < concurrency; ++i) {
            workers.emplace_back(run);
        }
        run();
    }
    if (error) {
        std::rethrow_exception(error);
    }
}
} // namespace tajs::platform
