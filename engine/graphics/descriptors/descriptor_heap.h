#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace tajs::graphics {
class DescriptorHeap {
public:
    DescriptorHeap() = default;
    DescriptorHeap(ID3D12Device& device, D3D12_DESCRIPTOR_HEAP_TYPE type, unsigned count,
                   D3D12_DESCRIPTOR_HEAP_FLAGS flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE, wchar_t const* name = nullptr,
                   unsigned frame_versions = 0, bool gpu_publication = false);
    DescriptorHeap(DescriptorHeap const&) = delete;
    DescriptorHeap& operator=(DescriptorHeap const&) = delete;
    DescriptorHeap(DescriptorHeap&&) noexcept = default;
    DescriptorHeap& operator=(DescriptorHeap&&) noexcept = default;

    ID3D12DescriptorHeap* native() const;
    // Versioned heaps publish changes only into the caller's fence-safe frame slot.
    // The slot must be fence-safe. A list enables Tier 4 propagation from a
    // previously published GPU heap; genuinely new descriptors still originate
    // in the CPU shadow. Copy sources stay immutable until their receiving slot
    // retires. Call once per submission, before its first descriptor use.
    void begin_frame(unsigned slot, ID3D12GraphicsCommandList* list = nullptr);
    struct PublicationStats {
        unsigned cpu_descriptors = 0;
        unsigned gpu_descriptors = 0;
        unsigned gpu_ranges = 0;
    };
    [[nodiscard]] PublicationStats publication_stats() const { return publication_stats_; }
    D3D12_CPU_DESCRIPTOR_HANDLE cpu(unsigned slot) const;
    D3D12_GPU_DESCRIPTOR_HANDLE gpu(unsigned slot) const;

private:
    void check_slot(unsigned slot) const;

    struct HeapVersion {
        Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap;
        std::uint64_t                                revision = 0;
    };

    struct FrameVersion {
        std::shared_ptr<HeapVersion> published;
        std::shared_ptr<HeapVersion> copy_source;
    };

    std::shared_ptr<HeapVersion> acquire_version();

    // The pool owns one reference. A frame slot and each queued copy reader
    // own another; only pool-only heaps are available for reuse.
    std::vector<std::shared_ptr<HeapVersion>>    heap_pool_;
    std::vector<FrameVersion>                    versions_;
    mutable std::vector<std::uint64_t>           slot_revisions_;
    mutable std::uint64_t                        revision_ = 0;
    unsigned                                     version_slot_ = 0;
    ID3D12Device*                                device_ = nullptr;
    D3D12_DESCRIPTOR_HEAP_TYPE                   type_ = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> heap_;
    D3D12_CPU_DESCRIPTOR_HANDLE                  cpu_start_{};
    D3D12_GPU_DESCRIPTOR_HANDLE                  gpu_start_{};
    unsigned                                     count_ = 0;
    unsigned                                     increment_ = 0;
    bool                                         shader_visible_ = false;
    bool                                         gpu_publication_ = false;
    std::wstring                                 name_;
    PublicationStats                             publication_stats_;
};
} // namespace tajs::graphics
