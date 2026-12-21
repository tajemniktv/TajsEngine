#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>

namespace tajs::graphics {
class CommandQueue;
class Device;
struct UploadStagingStats;

// Direct-queue owner only. Copies target fresh storage or unpublished mip levels. A direct queue dependency makes all subsequent draws safe.
class CopyQueue {
public:
    CopyQueue();
    ~CopyQueue();
    CopyQueue(CopyQueue const&) = delete;
    CopyQueue& operator=(CopyQueue const&) = delete;

    [[nodiscard]] bool try_upload(Device& device, std::function<void(ID3D12Resource&)> const& fill,
                                  std::span<Microsoft::WRL::ComPtr<ID3D12Resource> const> destinations,
                                  std::span<std::size_t const> lengths, std::size_t bytes);
    using Record = std::function<void(CommandQueue&, ID3D12GraphicsCommandList&, ID3D12Resource&)>;
    [[nodiscard]] bool try_copy(Device& device, std::function<void(ID3D12Resource&)> const& fill,
                                std::span<Microsoft::WRL::ComPtr<ID3D12Resource> const> destinations, std::size_t bytes,
                                Record const& record);
    void collect();
    void wait_idle();
    void quarantine_device(HRESULT reason) noexcept;
    void append_stats(UploadStagingStats& stats) const;

private:
    struct State;
    std::unique_ptr<State> state_;
};
} // namespace tajs::graphics
