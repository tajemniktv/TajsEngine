#include "engine/graphics/commands/copy_queue.h"

#include "engine/graphics/commands/command_queue.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

#include <stdexcept>
#include <vector>

namespace tajs::graphics {
using Microsoft::WRL::ComPtr;

struct CopyQueue::State {
    explicit State(Device& device) : queue(device.native(), D3D12_COMMAND_LIST_TYPE_COPY, device.capabilities().copy_timestamps) {}
    CommandQueue  queue;
    std::uint64_t submissions = 0, bytes = 0, fallbacks = 0;
};
CopyQueue::CopyQueue() = default;
CopyQueue::~CopyQueue() {
    if (state_) {
        try {
            state_->queue.wait_idle();
        } catch (...) {
            // Device loss invalidates the outstanding work.
        }
    }
}

void CopyQueue::collect() {
    if (state_)
        state_->queue.collect_diagnostics();
}

void CopyQueue::wait_idle() {
    if (state_)
        state_->queue.wait_idle();
}

void CopyQueue::quarantine_device(HRESULT const reason) noexcept {
    if (state_) {
        state_->queue.quarantine_device(reason);
    }
}

void CopyQueue::append_stats(UploadStagingStats& stats) const {
    if (state_) {
        stats.copy_bytes = state_->bytes;
        stats.copy_submissions = state_->submissions;
        stats.copy_fallbacks = state_->fallbacks;
        stats.transient_allocations += state_->submissions;
        stats.staged_bytes += state_->bytes;
    }
}

bool CopyQueue::try_upload(Device& device, std::function<void(ID3D12Resource&)> const& fill,
                           std::span<ComPtr<ID3D12Resource> const> destinations, std::span<std::size_t const> lengths, std::size_t bytes) {
    return try_copy(device, fill, destinations, bytes, [&](CommandQueue&, ID3D12GraphicsCommandList& list, ID3D12Resource& staging) {
        std::uint64_t offset = 0;
        if (lengths.size() != destinations.size())
            throw std::invalid_argument("Each static copy requires a staged length.");
        for (std::size_t i = 0; i < destinations.size(); ++i) {
            auto const& destination = destinations[i];
            auto const  length = lengths[i];
            if (length > bytes - offset || length > destination->GetDesc().Width)
                throw std::invalid_argument("Static copy exceeds its staging arena.");
            list.CopyBufferRegion(destination.Get(), 0, &staging, offset, length);
            offset += length;
        }
        if (offset != bytes)
            throw std::invalid_argument("Static copy did not consume its staging arena.");
    });
}

bool CopyQueue::try_copy(Device& device, std::function<void(ID3D12Resource&)> const& fill,
                         std::span<ComPtr<ID3D12Resource> const> destinations, std::size_t bytes, Record const& record) {
    if (!state_)
        state_ = std::make_unique<State>(device);
    auto& queue = state_->queue;
    auto* list = queue.try_begin();
    if (!list) {
        ++state_->fallbacks;
        return false;
    }
    try {
        // Keep both sides alive until *copy* completion even when the caller
        // drops its result before recording any graphics work. Slot admission
        // bounds peak staging to at most one arena per in-flight submission.
        auto  retained = std::make_shared<std::vector<ComPtr<ID3D12Resource>>>(destinations.begin(), destinations.end());
        auto* staging = retained
                            ->emplace_back(create_buffer(device.native(), bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                                         L"Copy queue staging", MemorySubsystem::Upload))
                            .Get();
        fill(*staging);
        queue.retain_recording_owner(retained);
        record(queue, *list, *staging);
        queue.execute();
        queue.retire(false);
        device.enqueue_wait(queue.native_fence(), queue.last_submission());
        ++state_->submissions;
        state_->bytes += bytes;
    } catch (...) {
        if (queue.is_recording())
            queue.cancel_recording();
        throw;
    }
    return true;
}
} // namespace tajs::graphics
