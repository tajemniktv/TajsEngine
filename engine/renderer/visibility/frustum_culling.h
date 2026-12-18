#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/renderer/frame/frame_pipelines.h"
#include "engine/renderer/visibility/indirect_draws.h"
#include "engine/renderer/diagnostics/submissions.h"

#include <d3d12.h>
#include <DirectXMath.h>
#include <wrl/client.h>

#include <array>
#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace tajs::graphics {
class Device;
}

namespace tajs::renderer {
class DepthPyramid;
// One camera publication owns the mapping. A completed submission can
// only wake its own selection. The GPU never writes into a live page table.
struct PageFeedback {
    std::optional<std::array<float, 6>>    pose;
    std::size_t                            pages = 0;
    std::vector<unsigned>                  blocks;
    Microsoft::WRL::ComPtr<ID3D12Resource> readback;
    std::atomic_bool                       pending = false;
    std::atomic_bool                       visible = false;
};
struct SubmissionReadback {
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
    unsigned                               blocks = 0;
    unsigned                               views = 0;
    void collect(GeometrySubmissions& result) const;
};

struct DepthPredictionCounts {
    std::size_t candidates = 0, predicted = 0, recovered = 0, repeated = 0, final_visible = 0;
};

// Explicit diagnostics only. A candidate is one command/instance pair.
// The final draw stream cannot distinguish frustum, LOD and depth rejects.
struct CullingDecision {
    unsigned source_row, first_index, index_count;
    bool     submitted, predicted;
};
struct CullingGrid {
    unsigned                  width, height;
    std::vector<std::uint8_t> rgba;
};
struct DetailAdmission {
    unsigned limit = ~0U;
    unsigned admitted = 0;
    unsigned rejected = 0;
    unsigned incomplete_parents = 0;
};
struct CullingDecisions {
    std::vector<CullingDecision> rows;
    bool                         prediction_measured = false;
    DetailAdmission              detail;
    [[nodiscard]] DepthPredictionCounts counts() const;
    // Command-major. Gray omitted, green submitted, orange prediction only,
    // blue recovered, cyan repeated. Transparent padding marks the final row.
    [[nodiscard]] CullingGrid grid(unsigned columns = 256) const;
};
class FrustumCulling {
    using Buffer = Microsoft::WRL::ComPtr<ID3D12Resource>;

public:
    struct Publication {
        Buffer             bounds, commands, blocks, draw_arguments;
        IndirectDrawLayout layout;
        bool               resized = false;
        bool               persistent = false;
    };

    FrustumCulling(graphics::Device& device, std::filesystem::path const& assets);
    PipelinePreparation poll_pipeline(RenderResources& resources, FramePlan const& plan, bool wait);
    void retry_pipeline() {
        scalar_.job.retry();
        wave_.job.retry();
    }

    struct ThresholdUpdate {
        unsigned command;
        float    refine_below_w;
    };
    // Replace the unavailable child set for the current command publication.
    // Roots must stay pinned. Command indices are local to this layout.
    void update_missing_groups(std::span<unsigned const> unavailable, DetailAdmission admission = {});
    unsigned detail_limit() const { return admission_.limit; }
    void update_thresholds(std::span<ThresholdUpdate const> updates);

    Publication prepare(std::span<CullingBounds const> bounds, std::span<CullingBatch> batches, std::vector<CullingCommand> commands,
                        std::size_t source_count, ID3D12Resource* generated_bounds = nullptr, bool persistent = false,
                        bool writable_bounds = false);

    struct UpdateRange {
        std::size_t first, count;
    };
    struct BoundsPatch {
        ID3D12Resource*            target;
        std::vector<CullingBounds> data;
        std::vector<UpdateRange>   ranges;
    };
    [[nodiscard]] std::optional<BoundsPatch> prepare_patch(std::span<CullingBatch const> batches, std::span<unsigned const> dirty,
                                                           std::function<CullingBounds(unsigned, unsigned)> const& read) const;
    void invalidate_decisions() {
        prediction_.reset();
        shadow_count_ = 0;
        recorded_ = false;
    }
    [[nodiscard]] std::array<ID3D12Resource*, 4> retired_resources(Publication const& publication) const;
    void publish(Publication publication);

    void record(ID3D12GraphicsCommandList& list, DirectX::XMFLOAT4X4 const& view_projection, FrameOptions const& options,
                DepthPyramid const* depth = nullptr, ID3D12CommandSignature* identity = nullptr,
                DirectX::XMFLOAT4X4 const* depth_projection = nullptr);
    // The dirty views form a dense prefix independent of the physical atlas
    // slice. Views beyond the scratch budget retain the direct draw path.
    [[nodiscard]] unsigned prepare_shadows(unsigned requested);
    void record_shadows(ID3D12GraphicsCommandList& list, std::span<CullingVolume const> views, FrameOptions const& options);
    [[nodiscard]] unsigned shadow_capacity() const { return layout_.shadow_capacity(); }
    [[nodiscard]] unsigned shadow_count() const { return shadow_count_; }
    void record_feedback(ID3D12GraphicsCommandList& list, std::shared_ptr<PageFeedback> const& feedback,
                         SubmissionReadback const* counters) const;
    SubmissionReadback copy_counts(ID3D12GraphicsCommandList& list, bool shadows) const;
    void predicate_recovery(ID3D12GraphicsCommandList& list) const;
    void draw(ID3D12GraphicsCommandList& list, CullingBatch const& batch, bool shadow = false, unsigned view = 0) const;
    // Explicit diagnostics only. Never read back indirect arguments in a normal frame.
    [[nodiscard]] std::vector<unsigned> capture_counts();
    [[nodiscard]] CullingDecisions capture_decisions();
    [[nodiscard]] DepthPredictionCounts capture_prediction();
    [[nodiscard]] std::vector<std::vector<unsigned>> capture_shadow_counts();

private:
    using NativePipeline = Microsoft::WRL::ComPtr<ID3D12PipelineState>;
    struct Variant {
        PipelineJob<NativePipeline> job;
        NativePipeline              pipeline;
    };
    void dispatch(ID3D12GraphicsCommandList& list, DirectX::XMFLOAT4X4 const& view_projection, FrameOptions const& options,
                  DepthPyramid const* depth, ID3D12Resource* volumes, DirectX::XMFLOAT4X4 const* depth_projection = nullptr);
    [[nodiscard]] std::vector<std::vector<unsigned>> read_counts(ID3D12Resource& buffer, unsigned views, bool identity,
                                                                 std::span<std::uint8_t> visible = {});

    graphics::Device&        device_;
    std::filesystem::path    assets_;
    Variant                  scalar_, wave_;
    graphics::DescriptorHeap null_depth_;
    DetailAdmission          admission_;
    void replace_commands(std::span<CullingCommand const> commands, std::span<unsigned const> blocked);
    std::vector<unsigned>                          blocked_parents_;
    IndirectDrawLayout                             layout_;
    bool                                           recorded_ = false;
    bool                                           shadow_recorded_ = false;
    unsigned                                       shadow_count_ = 0;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>    root_;
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> signature_, recorded_identity_;
    bool                                           persistent_ = false;
    Buffer                                         bounds_, commands_, blocks_;
    Buffer                                         draw_arguments_, shadow_arguments_;
    std::shared_ptr<Buffer>                        prediction_;
};
} // namespace tajs::renderer
