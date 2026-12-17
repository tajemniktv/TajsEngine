#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <vector>

namespace tajs::graphics {
class Fence {
public:
    explicit Fence(ID3D12Device& device);
    ~Fence();
    Fence(Fence const&) = delete;
    Fence& operator=(Fence const&) = delete;

    [[nodiscard]] ID3D12Fence& native() const { return *fence_.Get(); }
    std::uint64_t signal(ID3D12CommandQueue& queue);
    void wait(std::uint64_t value);
    [[nodiscard]] HANDLE readiness_event(std::uint64_t value);
    [[nodiscard]] std::uint64_t latest() const { return value_; }
    [[nodiscard]] std::uint64_t completed() const;
    [[nodiscard]] std::uint64_t diagnostics_id() const { return diagnostics_id_; }

private:
    ID3D12Device&                       device_;
    std::uint64_t                       diagnostics_id_;
    Microsoft::WRL::ComPtr<ID3D12Fence> fence_;
    HANDLE                              event_ = nullptr;
    HANDLE                              readiness_ = nullptr;
    std::vector<std::uint64_t>          armed_;
    std::uint64_t                       value_ = 0;
};
} // namespace tajs::graphics
