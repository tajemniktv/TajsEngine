#include "engine/graphics/synchronization/fence.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/diagnostics/device_removed.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/core/log.h"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace tajs::graphics {
Fence::Fence(ID3D12Device& device) : device_(device), diagnostics_id_(diagnostics::next_id()) {
    check(device_.CreateFence(0U, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "Create graphics fence");
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (event_ == nullptr) {
        check(HRESULT_FROM_WIN32(GetLastError()), "Create fence event");
    }
}

Fence::~Fence() {
    if (readiness_)
        CloseHandle(readiness_);
    CloseHandle(event_);
}

HANDLE Fence::readiness_event(std::uint64_t value) {
    if (value > latest())
        throw std::invalid_argument("Cannot wait for an unissued graphics fence.");
    auto const done = completed();
    if (done >= value)
        return nullptr;

    // A window can wake for input many times before the same slot retires.
    // Keep at most one registration per in-flight submission. The owner
    // rechecks the fence after each wake, including coalesced notifications.
    if (!readiness_) {
        readiness_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!readiness_)
            check(HRESULT_FROM_WIN32(GetLastError()), "Create graphics readiness event");
    }
    std::erase_if(armed_, [done](auto target) { return target <= done; });
    if (std::ranges::find(armed_, value) == armed_.end()) {
        armed_.push_back(value);
        if (auto const hr = fence_->SetEventOnCompletion(value, readiness_); FAILED(hr)) {
            armed_.pop_back();
            check_device_removed(device_, "Arm graphics readiness event");
            check(hr, "Arm graphics readiness event");
        }
    }
    return readiness_;
}

std::uint64_t Fence::signal(ID3D12CommandQueue& queue) {
    auto const next_value = value_ + 1U;
    if (HRESULT const signal = queue.Signal(fence_.Get(), next_value); FAILED(signal)) {
        check_device_removed(device_, "Signal graphics fence");
        check(signal, "Signal graphics fence");
    }
    value_ = next_value;
    return value_;
}

std::uint64_t Fence::completed() const {
    auto const value = fence_->GetCompletedValue();
    if (value == UINT64_MAX) {
        check_device_removed(device_, "Check graphics fence");
        check(E_UNEXPECTED, "Read graphics fence removal sentinel");
    }
    return value;
}

void Fence::wait(std::uint64_t const value) {
    if (completed() >= value) {
        return;
    }
    diagnostics::Scope wait("GPU.Fence.CpuWait", diagnostics::Category::Wait, diagnostics_id_, diagnostics::EventKind::CpuWait);
    wait.detail("Target fence value " + std::to_string(value));
    if (HRESULT const set_event = fence_->SetEventOnCompletion(value, event_); FAILED(set_event)) {
        check_device_removed(device_, "Set fence completion event");
        check(set_event, "Set fence completion event");
    }

    // A slow submission, including a driver compiling a shader on first use,
    // still owns its resources. Unwinding on a wall-clock timeout lets those
    // resources die while the queue is reading them. Only a completed fence
    // or an actual device failure establishes the end of that lifetime.
    auto const started = GetTickCount64();
    for (;;) {
        DWORD const wait_result = WaitForSingleObject(event_, 30'000U);
        DWORD const wait_error = wait_result == WAIT_FAILED ? GetLastError() : static_cast<DWORD>(ERROR_SUCCESS);
        auto const  observed = completed();
        check_device_removed(device_, "Wait for graphics fence");
        if (wait_result == WAIT_FAILED) {
            check(HRESULT_FROM_WIN32(wait_error), "Wait for graphics fence");
        }
        if (observed >= value) {
            return;
        }
        if (wait_result == WAIT_TIMEOUT) {
            auto const elapsed = GetTickCount64() - started;
            core::log_format(core::LogLevel::Warning, "d3d12", "Waiting for graphics fence {} after {} ms, completed {}.", value, elapsed,
                             observed);
            auto event = diagnostics::make_event(diagnostics::EventKind::Diagnostic, diagnostics::Category::Wait, "GPU.Fence.Slow",
                                                 "Submission still in flight");
            event.related_id = diagnostics_id_;
            event.payload = {value, observed, elapsed, 0};
            static_cast<void>(diagnostics::record(event));
        }
    }
}
} // namespace tajs::graphics
