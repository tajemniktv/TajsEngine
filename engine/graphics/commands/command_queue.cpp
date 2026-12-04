#include "engine/graphics/commands/command_queue.h"

#include "engine/graphics/d3d12/device.h"

#include <stdexcept>

namespace tajs::graphics {

CommandQueue::CommandQueue(ID3D12Device &device) : fence_(device) {
    constexpr auto type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    const D3D12_COMMAND_QUEUE_DESC queue_desc{.Type = type};
    check(device.CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue_)), "Create graphics queue");
    check(queue_->SetName(L"Direct graphics queue"), "Name graphics queue");
    check(device.CreateCommandAllocator(type, IID_PPV_ARGS(&allocator_)), "Create command allocator");
    check(device.CreateCommandList(0, type, allocator_.Get(), nullptr, IID_PPV_ARGS(&list_)), "Create command list");
    check(list_->SetName(L"Direct graphics command list"), "Name graphics command list");
    check(list_->Close(), "Close initial command list");
}

std::uint64_t CommandQueue::timestamp_frequency() const {
    UINT64 frequency = 0;
    check(queue_->GetTimestampFrequency(&frequency), "Get graphics timestamp frequency");
    return frequency;
}

ID3D12GraphicsCommandList &CommandQueue::begin() {
    require_idle();
    state_ = State::Failed;
    check(allocator_->Reset(), "Reset command allocator");
    check(list_->Reset(allocator_.Get(), nullptr), "Reset command list");
    state_ = State::Recording;
    return *list_.Get();
}

ID3D12GraphicsCommandList &CommandQueue::recording_list() const {
    if (state_ != State::Recording) {
        throw std::logic_error("The graphics command list is not recording.");
    }
    return *list_.Get();
}

void CommandQueue::execute() {
    auto &list = recording_list();
    state_ = State::Failed;
    check(list.Close(), "Close command list");
    ID3D12CommandList *lists[] = {&list};
    queue_->ExecuteCommandLists(1, lists);
    state_ = State::Submitted;
}

void CommandQueue::retire() {
    if (state_ != State::Submitted) {
        throw std::logic_error("There is no submitted graphics command list to retire.");
    }
    state_ = State::Failed;
    fence_.signal_and_wait(*queue_.Get());
    state_ = State::Idle;
}

void CommandQueue::require_idle() const {
    if (state_ != State::Idle) {
        throw std::logic_error("The graphics command queue has not retired its command list.");
    }
}

} // namespace tajs::graphics
