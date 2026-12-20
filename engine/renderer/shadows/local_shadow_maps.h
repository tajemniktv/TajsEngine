#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/renderer/emitters/lights.h"

#include <cstdint>
#include <limits>
#include <span>
#include <vector>

namespace tajs::graphics {
class Device;
}

namespace tajs::renderer {
inline constexpr auto no_local_shadow_slice = std::numeric_limits<std::uint32_t>::max();

// Counts refer to sample rows, excluding the dedicated sun. Shared rows
// include the first sample in each group using a centroid projection.
struct ShadowAtlasCoverage {
    unsigned unmapped = 0;
    unsigned shared = 0;
};
ShadowAtlasCoverage shadow_atlas_coverage(std::span<AnalyticLight const> rows);

// In scene order, reserve six contiguous views per point/wide spot, one per
// narrow spot, and one bounds-fitted view per additional directional emitter.
// Only the supplied lights change. The caller can stage their GPU records before committing the atlas.
std::vector<DirectX::XMFLOAT4X4> plan_local_shadow_matrices(std::span<AnalyticLight> lights, unsigned layer_budget,
                                                            scene::Bounds const* bounds = nullptr);

class LocalShadowMaps {
public:
    static constexpr unsigned extent = 512;
    static constexpr unsigned page_extent = 64;
    static constexpr unsigned pages_per_axis = extent / page_extent;
    static constexpr unsigned pages_per_slice = pages_per_axis * pages_per_axis;
    static_assert(pages_per_slice == 64);
    static constexpr std::uint64_t all_pages = ~std::uint64_t{0};
    // Row-major page mask of the caster projected into one local depth slice.
    static std::uint64_t caster_pages(DirectX::XMFLOAT4X4 const& view_projection, scene::Bounds const& caster);
    static constexpr unsigned max_layers = D3D12_REQ_TEXTURE2D_ARRAY_AXIS_DIMENSION;
    static unsigned layer_budget(graphics::Device const& device);

    explicit LocalShadowMaps(graphics::Device& device, std::vector<DirectX::XMFLOAT4X4> matrices = {});

    // Refresh the CPU SRV after committing a prepared atlas, and retain replaced GPU backing until retirement.
    void publish(std::vector<DirectX::XMFLOAT4X4> matrices);
    // Publication defines projection identity. Only map consumers need depth storage.
    void prepare();
    void swap_storage(LocalShadowMaps& other) noexcept;
    unsigned layers() const { return layers_; }
    std::span<DirectX::XMFLOAT4X4 const> matrices() const { return matrices_; }
    ID3D12Resource& resource() const { return *depth_.Get(); }
    D3D12_CPU_DESCRIPTOR_HANDLE dsv(unsigned slice) const;
    void write_srv(D3D12_CPU_DESCRIPTOR_HANDLE destination) const;

    // Bracket all slice clears and draws. Empty atlases need no transitions.
    void begin_depth(ID3D12GraphicsCommandList& list) const;
    void end_depth(ID3D12GraphicsCommandList& list) const;

private:
    graphics::Device&                      device_;
    graphics::DescriptorHeap               slices_;
    Microsoft::WRL::ComPtr<ID3D12Resource> depth_;
    unsigned                               layers_ = 0;
    std::vector<DirectX::XMFLOAT4X4>       matrices_;
};
} // namespace tajs::renderer
