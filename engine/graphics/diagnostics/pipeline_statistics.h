#pragma once

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

#include <cstring>
#include <span>
#include <stdexcept>

namespace tajs::graphics {
// Direct-list intervals. Keep the query and its readback alive until
// the submission retires. Do not reuse the slot before reading its result.
class PipelineStatistics {
public:
    explicit PipelineStatistics(Device& device, unsigned capacity = 1) : capacity_(capacity) {
        D3D12_QUERY_HEAP_DESC const description{.Type = D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS, .Count = capacity, .NodeMask = 0U};
        check(device.native().CreateQueryHeap(&description, IID_PPV_ARGS(&heap_)), "Create pipeline statistics query");
        readback_ = create_buffer(device.native(), capacity * sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS), D3D12_HEAP_TYPE_READBACK,
                                  D3D12_RESOURCE_STATE_COPY_DEST, L"Pipeline statistics", MemorySubsystem::Diagnostics);
    }

    void begin(ID3D12GraphicsCommandList& list, unsigned index = 0) const {
        if (index >= capacity_)
            throw std::out_of_range("Pipeline statistics capacity exceeded.");
        list.BeginQuery(heap_.Get(), D3D12_QUERY_TYPE_PIPELINE_STATISTICS, index);
    }

    void close(ID3D12GraphicsCommandList& list, unsigned index) const {
        list.EndQuery(heap_.Get(), D3D12_QUERY_TYPE_PIPELINE_STATISTICS, index);
    }

    void resolve(ID3D12GraphicsCommandList& list, unsigned count) const {
        if (count > capacity_)
            throw std::out_of_range("Invalid pipeline statistics prefix.");
        if (count)
            list.ResolveQueryData(heap_.Get(), D3D12_QUERY_TYPE_PIPELINE_STATISTICS, 0U, count, readback_.Get(), 0U);
    }

    void end(ID3D12GraphicsCommandList& list) const {
        close(list, 0U);
        resolve(list, 1U);
    }

    bool read(std::span<D3D12_QUERY_DATA_PIPELINE_STATISTICS> counters) const {
        if (counters.empty() || counters.size() > capacity_)
            return false;
        D3D12_RANGE const range{.Begin = 0U, .End = counters.size_bytes()};
        void*             data = nullptr;
        if (FAILED(readback_->Map(0U, &range, &data)))
            return false;
        std::memcpy(counters.data(), data, counters.size_bytes());
        constexpr D3D12_RANGE no_writes{};
        readback_->Unmap(0U, &no_writes);
        return true;
    }

    [[nodiscard]] D3D12_QUERY_DATA_PIPELINE_STATISTICS result() const {
        D3D12_QUERY_DATA_PIPELINE_STATISTICS counters{};
        if (!read({&counters, 1}))
            throw std::runtime_error("Map completed pipeline statistics");
        return counters;
    }

private:
    unsigned                                capacity_;
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> heap_;
    Microsoft::WRL::ComPtr<ID3D12Resource>  readback_;
};
} // namespace tajs::graphics
