#pragma once

#include "engine/graphics/synchronization/fence.h"

#include <array>

namespace tajs::graphics {

class CommandQueue {
public:
    explicit CommandQueue(ID3D12Device &device);

    ID3D12CommandQueue &native() const { return *queue_.Get(); }
    std::uint64_t timestamp_frequency() const;
    ID3D12GraphicsCommandList &begin();
    ID3D12GraphicsCommandList &recording_list() const;
    void execute();
    static constexpr unsigned slot_count = 3;
    unsigned slot() const { return slot_; }
    void retire(bool wait);
    void wait_idle();

private:
    enum class State { Idle, Recording, Submitted, Failed };

    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
    struct SubmissionSlot {
        Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator;
        Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list;
        std::uint64_t fence = 0;
    };
    std::array<SubmissionSlot, slot_count> slots_;
    unsigned slot_ = 0;
    Fence fence_;
    State state_ = State::Idle;
};

} // namespace tajs::graphics
