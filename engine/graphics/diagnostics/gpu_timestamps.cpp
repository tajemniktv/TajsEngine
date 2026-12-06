#include "engine/graphics/diagnostics/gpu_timestamps.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

#include <limits>
#include <stdexcept>

namespace tajs::graphics
    {
    GpuTimestamps::GpuTimestamps(Device & graphics, unsigned const interval_count)
        : frequency_(graphics . timestamp_frequency()),
          count_(interval_count)
        {
        if (count_ == std::numeric_limits <unsigned>::max())
            {
            throw std::invalid_argument("The GPU timestamp interval count exceeds the query heap limit.");
            }
        ++count_;
        D3D12_QUERY_HEAP_DESC const desc{.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP, .Count = count_, .NodeMask = 0U};
        check(graphics . native() . CreateQueryHeap(&desc, IID_PPV_ARGS(&queries_)), "Create GPU timer query heap");
        readback_ = create_buffer(
                                  graphics . native(),
                                  count_ * sizeof(std::uint64_t),
                                  D3D12_HEAP_TYPE_READBACK,
                                  D3D12_RESOURCE_STATE_COPY_DEST,
                                  L"GPU pass timestamps"
                                 );
        }

    void GpuTimestamps::stamp(ID3D12GraphicsCommandList & list, unsigned const slot) const
        {
        if (slot >= count_)
            {
            throw std::out_of_range("GPU timestamp index is out of range.");
            }
        list . EndQuery(queries_ . Get(), D3D12_QUERY_TYPE_TIMESTAMP, slot);
        }

    void GpuTimestamps::resolve(ID3D12GraphicsCommandList & list) const
        {
        list . ResolveQueryData(queries_ . Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0U, count_, readback_ . Get(), 0U);
        }

    void GpuTimestamps::read(std::span <double> milliseconds, std::span <bool> available) const
        {
        if (milliseconds . size() != count_ - 1U || available . size() != milliseconds . size())
            {
            throw std::invalid_argument("GPU timestamp output does not match the interval count.");
            }
        D3D12_RANGE const read_range{.Begin = 0U, .End = count_ * sizeof(std::uint64_t)};
        void *            data = nullptr;
        check(readback_ -> Map(0U, &read_range, &data), "Map completed GPU timestamps");
        auto const * ticks = static_cast <std::uint64_t const *>(data);
        for (unsigned index = 0U; index < milliseconds . size(); ++index)
            {
            available[index]    = frequency_ != 0U && ticks[index + 1U] >= ticks[index];
            milliseconds[index] = available[index] ?
                                      static_cast <double>(ticks[index + 1U] - ticks[index]) * 1000.0 / static_cast <double>(frequency_) :
                                      0.0;
            }
        constexpr D3D12_RANGE no_writes{.Begin = 0U, .End = 0U};
        readback_ -> Unmap(0U, &no_writes);
        }
    } // namespace tajs::graphics
