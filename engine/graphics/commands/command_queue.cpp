#include "engine/graphics/commands/command_queue.h"

#include "engine/graphics/d3d12/device.h"

#include <stdexcept>

namespace tajs::graphics {

CommandQueue::CommandQueue(ID3D12Device &device) : fence_(device) {
    constexpr auto type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = type};
    check(device.CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue_)), "Create graphics queue");
    check(queue_->SetName(L"Direct graphics queue"), "Name graphics queue");
    for (auto &slot : slots_) {
        check(device.CreateCommandAllocator(type, IID_PPV_ARGS(&slot.allocator)), "Create command allocator");
        check(device.CreateCommandList(0, type, slot.allocator.Get(), nullptr, IID_PPV_ARGS(&slot.list)), "Create command list");
        check(slot.list->SetName(L"Direct graphics command list"), "Name graphics command list");
        check(slot.list->Close(), "Close initial command list");
    }
}

std::uint64_t CommandQueue::timestamp_frequency() const {
    UINT64 frequency = 0;
    check(queue_->GetTimestampFrequency(&frequency), "Get graphics timestamp frequency");
    return frequency;
}

ID3D12GraphicsCommandList &CommandQueue::begin() {
    if (state_ != State::Idle) {
        throw std::logic_error("The graphics queue cannot start a new command list.");
    }
    auto &slot = slots_[slot_];
    fence_.wait(slot.fence);
    state_ = State::Failed;
    check(slot.allocator->Reset(), "Reset command allocator");
    check(slot.list->Reset(slot.allocator.Get(), nullptr), "Reset command list");
    state_ = State::Recording;
    return *slot.list.Get();
}

ID3D12GraphicsCommandList &CommandQueue::recording_list() const {
    if (state_ != State::Recording) {
        throw std::logic_error("The graphics command list is not recording.");
    }
    return *slots_[slot_].list.Get();
}

void CommandQueue::execute() {
    auto &list = recording_list();
    state_ = State::Failed;
    check(list.Close(), "Close command list");
    ID3D12CommandList *lists[] = {&list};
    queue_->ExecuteCommandLists(1, lists);
    state_ = State::Submitted;
}

void CommandQueue::retire(bool wait) {
    if (state_ != State::Submitted) {
        throw std::logic_error("There is no submitted graphics command list to retire.");
    }
    state_ = State::Failed;
    slots_[slot_].fence = fence_.signal(*queue_.Get());
    slot_ = (slot_ + 1) % slot_count;
    state_ = State::Idle;
    if (wait) {
        wait_idle();
    }
}

void CommandQueue::wait_idle() {
    fence_.wait(fence_.latest());
}

} // namespace tajs::graphics
