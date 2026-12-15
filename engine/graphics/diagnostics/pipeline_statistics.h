#pragma once

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

#include <cstring>

namespace tajs::graphics {
// A single direct-list interval. Keep the query and its readback alive until
// the submission retires. Do not reuse the slot before reading its result.
class PipelineStatistics {
public:
    explicit PipelineStatistics(Device& device) {
        D3D12_QUERY_HEAP_DESC const description{.Type = D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS, .Count = 1U, .NodeMask = 0U};
        check(device.native().CreateQueryHeap(&description, IID_PPV_ARGS(&heap_)), "Create pipeline statistics query");
        readback_ = create_buffer(device.native(), sizeof(D3D12_QUERY_DATA_PIPELINE_STATISTICS), D3D12_HEAP_TYPE_READBACK,
                                  D3D12_RESOURCE_STATE_COPY_DEST, L"Pipeline statistics", MemorySubsystem::Diagnostics);
    }

    void begin(ID3D12GraphicsCommandList& list) const { list.BeginQuery(heap_.Get(), D3D12_QUERY_TYPE_PIPELINE_STATISTICS, 0U); }

    void end(ID3D12GraphicsCommandList& list) const {
        list.EndQuery(heap_.Get(), D3D12_QUERY_TYPE_PIPELINE_STATISTICS, 0U);
        list.ResolveQueryData(heap_.Get(), D3D12_QUERY_TYPE_PIPELINE_STATISTICS, 0U, 1U, readback_.Get(), 0U);
    }

    [[nodiscard]] D3D12_QUERY_DATA_PIPELINE_STATISTICS result() const {
        D3D12_QUERY_DATA_PIPELINE_STATISTICS counters{};
        D3D12_RANGE const                    range{.Begin = 0U, .End = sizeof(counters)};
        void*                                data = nullptr;
        check(readback_->Map(0U, &range, &data), "Map completed pipeline statistics");
        std::memcpy(&counters, data, sizeof(counters));
        constexpr D3D12_RANGE no_writes{};
        readback_->Unmap(0U, &no_writes);
        return counters;
    }

private:
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> heap_;
    Microsoft::WRL::ComPtr<ID3D12Resource>  readback_;
};
} // namespace tajs::graphics
