#pragma once

#include <d3d12.h>
#include <cstdint>

namespace tajs::graphics {
// PIX's native annotations are a capture backend, not a timing implementation.
// A compiled marker does not establish that a given RGP/driver can observe it.
bool begin_gpu_event(ID3D12GraphicsCommandList& list, char const* name, std::uint64_t correlation = 0) noexcept;
void end_gpu_event(ID3D12GraphicsCommandList& list) noexcept;

class GpuEventScope {
public:
    GpuEventScope(ID3D12GraphicsCommandList& list, char const* name, std::uint64_t correlation = 0) noexcept
        : list_(&list), active_(begin_gpu_event(list, name, correlation)) {}
    ~GpuEventScope() {
        if (active_)
            end_gpu_event(*list_);
    }
    GpuEventScope(GpuEventScope const&) = delete;
    GpuEventScope& operator=(GpuEventScope const&) = delete;

private:
    ID3D12GraphicsCommandList* list_;
    bool                       active_;
};

class GpuStageEvents {
public:
    explicit GpuStageEvents(ID3D12GraphicsCommandList& list) : list_(list) {}
    ~GpuStageEvents() { finish(); }
    GpuStageEvents(GpuStageEvents const&) = delete;
    GpuStageEvents& operator=(GpuStageEvents const&) = delete;
    void next(char const* name, std::uint64_t correlation = 0) noexcept {
        finish();
        if (name)
            active_ = begin_gpu_event(list_, name, correlation);
    }
    void finish() noexcept {
        if (active_)
            end_gpu_event(list_);
        active_ = false;
    }

private:
    ID3D12GraphicsCommandList& list_;
    bool                       active_ = false;
};
} // namespace tajs::graphics
