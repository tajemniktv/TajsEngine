#pragma once

#include "engine/renderer/transport/ray_layout.h"

#include <d3d12.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <span>
#include <unordered_map>

namespace tajs::graphics {
class Device;
class GpuTimestamps;
}

namespace tajs::renderer {
struct CompressedTopology {
    std::shared_ptr<CompressedPartitions const> partitions;
    Microsoft::WRL::ComPtr<ID3D12Resource>      words;
};

struct GpuBvhWork {
    unsigned    dispatches = 0;
    unsigned    jobs = 0;
    std::size_t topology_bytes = 0, scratch_bytes = 0, node_upload_bytes = 0;
};

struct CompressedPatch {
    ID3D12Resource*           predecessor;
    std::span<unsigned const> slots;
};

struct GpuBvhResult {
    Microsoft::WRL::ComPtr<ID3D12Resource>           nodes;
    unsigned                                         node_count = 0;
    std::unordered_map<std::uint32_t, std::uint32_t> roots;
    std::shared_ptr<CompressedTopology const>        compressed;
    GpuBvhWork                                       work;
    // Optional qualification intervals, read only after queue completion.
    std::shared_ptr<graphics::GpuTimestamps> timings;
};

class GpuBvhBuilder {
public:
    GpuBvhBuilder(graphics::Device& device, std::filesystem::path const& shaders);

    // Enqueue on the direct queue between submissions. All input and output buffers
    // use PIXEL_SHADER_RESOURCE at the boundary. Only pass nodes produced here
    // for a compatible pose refit or a bounded edit of that immutable atlas.
    [[nodiscard]] GpuBvhResult build(PackedRayGeometry const& atlas, ID3D12Resource& triangles, bool split,
                                     ID3D12Resource* previous_nodes = nullptr, RayPartitions const* partitions = nullptr) const;
    // The owner supplies a topology matched to this generation. Exact refits
    // share immutable job words while writing a distinct, fully owned atlas.
    [[nodiscard]] GpuBvhResult build_compressed(PackedRayGeometry const& atlas, ID3D12Resource& triangles, bool split,
                                                std::shared_ptr<CompressedPartitions const> partitions,
                                                std::shared_ptr<CompressedTopology const> previous = {}, bool measure = false,
                                                std::optional<CompressedPatch> patch = {}) const;

private:
    graphics::Device&                                   device_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>         root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>         pipeline_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>         partition_pipeline_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState>         compressed_pipeline_;
    std::filesystem::path                               compact_shader_;
    mutable std::once_flag                              compact_ready_;
    mutable Microsoft::WRL::ComPtr<ID3D12PipelineState> compact_pipeline_;
};
} // namespace tajs::renderer
