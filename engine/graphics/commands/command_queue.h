#pragma once

#include "engine/graphics/synchronization/fence.h"

namespace tajs::graphics {

class CommandQueue {
public:
    explicit CommandQueue(ID3D12Device &device);

    ID3D12CommandQueue &native() const { return *queue_.Get(); }
    std::uint64_t timestamp_frequency() const;
    ID3D12GraphicsCommandList &begin();
    ID3D12GraphicsCommandList &recording_list() const;
    void execute();
    void retire();
    void require_idle() const;

private:
    enum class State { Idle, Recording, Submitted, Failed };

    Microsoft::WRL::ComPtr<ID3D12CommandQueue> queue_;
    Microsoft::WRL::ComPtr<ID3D12CommandAllocator> allocator_;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> list_;
    Fence fence_;
    State state_ = State::Idle;
};

} // namespace tajs::graphics
