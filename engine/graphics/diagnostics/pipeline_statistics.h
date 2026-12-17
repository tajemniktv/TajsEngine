#pragma once

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

#include <cstring>
#include <span>
#include <stdexcept>

namespace tajs::graphics {
// Direct-list intervals. Keep the query and its readback alive until
// the submission retires. Do not reuse the slot before reading its result.
template <class Result, D3D12_QUERY_HEAP_TYPE HeapType, D3D12_QUERY_TYPE QueryType> class RasterQueries {
public:
    explicit RasterQueries(Device& device, unsigned capacity = 1) : capacity_(capacity) {
        D3D12_QUERY_HEAP_DESC const description{.Type = HeapType, .Count = capacity, .NodeMask = 0U};
        check(device.native().CreateQueryHeap(&description, IID_PPV_ARGS(&heap_)), "Create raster query");
        readback_ = create_buffer(device.native(), capacity * sizeof(Result), D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                                  L"Raster queries", MemorySubsystem::Diagnostics);
    }

    void begin(ID3D12GraphicsCommandList& list, unsigned index = 0) const {
        if (index >= capacity_)
            throw std::out_of_range("Raster queries capacity exceeded.");
        list.BeginQuery(heap_.Get(), QueryType, index);
    }

    void close(ID3D12GraphicsCommandList& list, unsigned index) const { list.EndQuery(heap_.Get(), QueryType, index); }

    void resolve(ID3D12GraphicsCommandList& list, unsigned count) const {
        if (count > capacity_)
            throw std::out_of_range("Invalid raster query prefix.");
        if (count)
            list.ResolveQueryData(heap_.Get(), QueryType, 0U, count, readback_.Get(), 0U);
    }

    void end(ID3D12GraphicsCommandList& list) const {
        close(list, 0U);
        resolve(list, 1U);
    }

    bool read(std::span<Result> counters) const {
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

    [[nodiscard]] Result result() const {
        Result counters{};
        if (!read({&counters, 1}))
            throw std::runtime_error("Map completed raster query");
        return counters;
    }

private:
    unsigned                                capacity_;
    Microsoft::WRL::ComPtr<ID3D12QueryHeap> heap_;
    Microsoft::WRL::ComPtr<ID3D12Resource>  readback_;
};
using PipelineStatistics =
    RasterQueries<D3D12_QUERY_DATA_PIPELINE_STATISTICS, D3D12_QUERY_HEAP_TYPE_PIPELINE_STATISTICS, D3D12_QUERY_TYPE_PIPELINE_STATISTICS>;
using OcclusionQueries = RasterQueries<std::uint64_t, D3D12_QUERY_HEAP_TYPE_OCCLUSION, D3D12_QUERY_TYPE_OCCLUSION>;
} // namespace tajs::graphics
