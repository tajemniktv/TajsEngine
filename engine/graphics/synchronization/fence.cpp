#include "engine/graphics/synchronization/fence.h"

#include "engine/graphics/d3d12/device.h"

#include <stdexcept>

namespace tajs::graphics {

Fence::Fence(ID3D12Device &device) : device_(device) {
    check(device_.CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)), "Create graphics fence");
    event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event_) {
        check(HRESULT_FROM_WIN32(GetLastError()), "Create fence event");
    }
}

Fence::~Fence() {
    CloseHandle(event_);
}

void Fence::signal_and_wait(ID3D12CommandQueue &queue) {
    const auto next_value = value_ + 1;
    const HRESULT signal = queue.Signal(fence_.Get(), next_value);
    if (FAILED(signal)) {
        check(device_.GetDeviceRemovedReason(), "Graphics device removed");
        check(signal, "Signal graphics fence");
    }
    value_ = next_value;
    check(fence_->SetEventOnCompletion(value_, event_), "Set fence completion event");

    const DWORD wait_result = WaitForSingleObject(event_, 30'000);
    const DWORD wait_error = wait_result == WAIT_FAILED ? GetLastError() : ERROR_SUCCESS;
    // Device removal can wake a fence wait as if the submitted work completed.
    check(device_.GetDeviceRemovedReason(), "Graphics device removed");
    if (wait_result == WAIT_FAILED) {
        check(HRESULT_FROM_WIN32(wait_error), "Wait for graphics fence");
    }
    if (wait_result != WAIT_OBJECT_0) {
        throw std::runtime_error("The GPU did not complete the submitted frame.");
    }
}

} // namespace tajs::graphics
