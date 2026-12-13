#pragma once

#include "tests/support/graphics.h"

#include <chrono>
#include <exception>
#include <future>
#include <thread>

namespace tajs::test {
// Hold the direct queue while exercising publication. Release it even if the
// operation fails or inadvertently waits for a submission.
template <class Work> void run_with_gpu_held(graphics::Device& device, Work work) {
    Microsoft::WRL::ComPtr<ID3D12Fence> gate;
    graphics::check(device.native().CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&gate)), "Create resource lifetime test gate");
    device.enqueue_wait(*gate.Get(), 1);
    std::promise<void> queued;
    auto               completion = queued.get_future();
    std::jthread       submitter([&] {
        try {
            work();
            queued.set_value();
        } catch (...) {
            queued.set_exception(std::current_exception());
        }
    });
    const auto         status = completion.wait_for(std::chrono::seconds(5));
    graphics::check(gate->Signal(1), "Release resource lifetime test gate");
    submitter.join();
    completion.get();
    require(status == std::future_status::ready, "Scene publication drained a queue with free submission slots.");
}

} // namespace tajs::test
