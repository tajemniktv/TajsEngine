#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <filesystem>
#include <unordered_map>

namespace tajs::graphics {
class Device;
}

namespace tajs::renderer {
class PackedRayGeometry;
struct RayPartitions;

struct GpuBvhResult {
    Microsoft::WRL::ComPtr<ID3D12Resource>           nodes;
    unsigned                                         node_count = 0;
    std::unordered_map<std::uint32_t, std::uint32_t> roots;
};

// Group-local sorts are reduced to a single binary root per mesh.
// A false result requests the existing CPU layout for the entire atlas.
[[nodiscard]] bool gpu_bvh_supported(PackedRayGeometry const& atlas);
[[nodiscard]] bool gpu_bvh_can_refit(PackedRayGeometry const& previous, PackedRayGeometry const& current);

class GpuBvhBuilder {
public:
    GpuBvhBuilder(graphics::Device& device, std::filesystem::path const& shaders);

    // Enqueue on the direct queue between submissions. All input and output buffers
    // use PIXEL_SHADER_RESOURCE at the boundary. Only pass nodes produced here for
    // the preceding generation of this atlas when gpu_bvh_can_refit accepts it.
    [[nodiscard]] GpuBvhResult build(PackedRayGeometry const& atlas, ID3D12Resource& triangles, bool split,
                                     ID3D12Resource* previous_nodes = nullptr, RayPartitions const* partitions = nullptr) const;

private:
    graphics::Device&                           device_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> pipeline_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> partition_pipeline_;
};
} // namespace tajs::renderer
