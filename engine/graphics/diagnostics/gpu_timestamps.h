#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <span>

namespace tajs::graphics
    {
    class Device;

    class GpuTimestamps
        {
        public:
            GpuTimestamps(Device & graphics, unsigned interval_count);

            void stamp(ID3D12GraphicsCommandList & list, unsigned slot) const;
            void resolve(ID3D12GraphicsCommandList & list) const;
            void read(std::span <double> milliseconds, std::span <bool> available) const;

        private:
            Microsoft::WRL::ComPtr <ID3D12QueryHeap> queries_;
            Microsoft::WRL::ComPtr <ID3D12Resource>  readback_;
            std::uint64_t                            frequency_;
            unsigned                                 count_;
        };
    } // namespace tajs::graphics
