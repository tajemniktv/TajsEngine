#pragma once

#include "engine/graphics/diagnostics/pipeline_statistics.h"
#include "engine/renderer/diagnostics/completed_frame.h"

namespace tajs::renderer {
// One interval per dirty projection plus primary depth, recovery depth and ordered layers.
// The recording callback owns the heap and readback through retirement.
struct GeometryQueries {
    graphics::PipelineStatistics  queries;
    graphics::OcclusionQueries    coverage;
    std::vector<GeometryInterval> intervals;

    GeometryQueries(graphics::Device& device, unsigned capacity) : queries(device, capacity), coverage(device, capacity) {
        intervals.reserve(capacity);
    }
    void resolve(ID3D12GraphicsCommandList& list) const {
        queries.resolve(list, static_cast<unsigned>(intervals.size()));
        coverage.resolve(list, static_cast<unsigned>(intervals.size()));
    }
    void publish(CompletedRenderFrame& frame) {
        std::vector<D3D12_QUERY_DATA_PIPELINE_STATISTICS> data(intervals.size());
        std::vector<std::uint64_t>                        samples(intervals.size());
        if (!queries.read(data) || !coverage.read(samples))
            return;
        for (size_t i = 0; i < data.size(); ++i) {
            auto& interval = intervals[i];
            interval.passing_samples = samples[i];
            interval.primitives = data[i].IAPrimitives;
            interval.vertex_invocations = data[i].VSInvocations;
            interval.clip_input = data[i].CInvocations;
            interval.clip_output = data[i].CPrimitives;
            interval.pixel_invocations = data[i].PSInvocations;
        }
        frame.geometry_intervals = std::move(intervals);
    }
};

class GeometryQueryScope {
public:
    template <class Label>
    GeometryQueryScope(GeometryQueries* owner, ID3D12GraphicsCommandList& list, Stage stage, Label label) : owner_(owner), list_(list) {
        if (owner_) {
            index_ = static_cast<unsigned>(owner_->intervals.size());
            owner_->intervals.push_back({stage, label()});
            owner_->queries.begin(list_, index_);
            owner_->coverage.begin(list_, index_);
        }
    }
    GeometryQueryScope(GeometryQueryScope const&) = delete;
    ~GeometryQueryScope() {
        if (owner_) {
            owner_->coverage.close(list_, index_);
            owner_->queries.close(list_, index_);
        }
    }

private:
    GeometryQueries*           owner_;
    ID3D12GraphicsCommandList& list_;
    unsigned                   index_ = 0;
};
} // namespace tajs::renderer
