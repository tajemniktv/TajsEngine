#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <vector>

namespace tajs::graphics
    {
    class DescriptorHeap
        {
        public:
            DescriptorHeap() = default;
            DescriptorHeap(
                    ID3D12Device &              device,
                    D3D12_DESCRIPTOR_HEAP_TYPE  type,
                    unsigned                    count,
                    D3D12_DESCRIPTOR_HEAP_FLAGS flags          = D3D12_DESCRIPTOR_HEAP_FLAG_NONE,
                    const wchar_t *             name           = nullptr,
                    unsigned                    frame_versions = 0
                    );
            DescriptorHeap(const DescriptorHeap &)                 = delete;
            DescriptorHeap & operator=(const DescriptorHeap &)     = delete;
            DescriptorHeap(DescriptorHeap &&) noexcept             = default;
            DescriptorHeap & operator=(DescriptorHeap &&) noexcept = default;

            ID3D12DescriptorHeap *      native() const;
            // Versioned heaps publish changes only into the caller's fence-safe frame slot.
            void                        begin_frame(unsigned slot);
            D3D12_CPU_DESCRIPTOR_HANDLE cpu(unsigned slot) const;
            D3D12_GPU_DESCRIPTOR_HANDLE gpu(unsigned slot) const;

        private:
            void check_slot(unsigned slot) const;

            struct FrameVersion
                {
                Microsoft::WRL::ComPtr <ID3D12DescriptorHeap> heap;
                std::uint64_t                                 revision = 0;
                };

            std::vector <FrameVersion>                    versions_;
            mutable std::vector <std::uint64_t>           slot_revisions_;
            mutable std::uint64_t                         revision_     = 0;
            unsigned                                      version_slot_ = 0;
            ID3D12Device *                                device_       = nullptr;
            D3D12_DESCRIPTOR_HEAP_TYPE                    type_         = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
            Microsoft::WRL::ComPtr <ID3D12DescriptorHeap> heap_;
            D3D12_CPU_DESCRIPTOR_HANDLE                   cpu_start_{};
            D3D12_GPU_DESCRIPTOR_HANDLE                   gpu_start_{};
            unsigned                                      count_          = 0;
            unsigned                                      increment_      = 0;
            bool                                          shader_visible_ = false;
        };
    } // namespace tajs::graphics
