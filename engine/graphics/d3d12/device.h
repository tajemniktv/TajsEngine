#pragma once

#include "engine/graphics/commands/command_queue.h"
#include "engine/graphics/presentation/swap_chain.h"

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace tajs::graphics {

void check(HRESULT result, const char *operation);

struct VideoMemoryBudget {
    std::uint64_t budget_bytes;
    std::uint64_t usage_bytes;
    std::uint64_t available_for_reservation_bytes;
    std::uint64_t reserved_bytes;
};

class Device {
public:
    static constexpr DXGI_FORMAT color_format = DXGI_FORMAT_R8G8B8A8_UNORM;

    Device(HWND window, bool warp, bool validation);
    ~Device();
    Device(const Device &) = delete;
    Device &operator=(const Device &) = delete;

    ID3D12Device &native() const { return *device_.Get(); }
    std::uint64_t timestamp_frequency() const;
    std::optional<VideoMemoryBudget> video_memory_budget(
        DXGI_MEMORY_SEGMENT_GROUP segment = DXGI_MEMORY_SEGMENT_GROUP_LOCAL) const;
    ID3D12GraphicsCommandList &begin();
    void submit(bool present_frame = false, bool wait = true);
    void wait_idle();
    unsigned command_slot() const { return commands_->slot(); }
    void resize_swap_chain(unsigned width, unsigned height);
    void copy_to_back_buffer(ID3D12Resource &image);

    Microsoft::WRL::ComPtr<ID3D12Resource> upload(std::span<const std::byte> bytes) const;
    std::vector<std::uint8_t> read_rgba(ID3D12Resource &image);
    std::vector<std::uint8_t> read_texture_2d(ID3D12Resource &image, D3D12_RESOURCE_STATES current_state);

    static void transition(ID3D12GraphicsCommandList &list, ID3D12Resource &resource,
                           D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after);

private:
    void validate(bool clear);

    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    Microsoft::WRL::ComPtr<IDXGIAdapter3> adapter_;
    Microsoft::WRL::ComPtr<ID3D12InfoQueue> info_;
    UINT64 validation_cursor_ = 0;
    std::optional<CommandQueue> commands_;
    std::optional<SwapChain> swap_chain_;
};

} // namespace tajs::graphics
