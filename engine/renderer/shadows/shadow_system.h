#pragma once

#include "engine/renderer/shadows/local_shadow_maps.h"
#include "engine/renderer/shadows/directional_cascades.h"
#include "engine/scene/document.h"

#include <array>
#include <span>
#include <vector>

namespace tajs::renderer {
class RenderScene;

struct LocalShadowRegions {
    // Limit repeated scene draws when changes are scattered across a slice.
    // Zero rectangles denotes a full update.
    std::array<D3D12_RECT, 4> rectangles{};
    unsigned                  count = 0;
};

struct LocalShadowPageStats {
    unsigned    resident_pages = 0;
    unsigned    updated_pages = 0;
    unsigned    draw_regions = 0;
    std::size_t mask_bytes = 0;
};

class ShadowSystem {
public:
    ShadowSystem(graphics::Device& graphics, graphics::DescriptorHeap const& dsvs, graphics::DescriptorHeap const& srvs);

    unsigned layer_budget() const { return layer_budget_; }
    LocalShadowMaps& local_maps() { return local_shadows_; }
    DirectX::XMFLOAT4X4 const& light_view_projection() const { return light_view_projection_; }
    DirectX::XMFLOAT4 const& direction_to_light() const { return direction_to_light_; }
    bool directional_ready() const { return directional_ready_ && cascades_.ready(); }
    bool local_ready() const { return local_ready_; }
    bool has_local_views() const { return !local_shadows_.matrices().empty(); }

    bool tracks_local_pages() const { return !dirty_pages_.empty(); }
    LocalShadowPageStats const& local_page_stats() const { return local_page_stats_; }
    void begin_frame(bool paged_local_shadows);
    void publish(scene::Bounds const& bounds, DirectX::XMFLOAT3 direction, float clip_near, bool casters_changed, bool local_views_changed,
                 std::span<scene::Bounds const> changed_casters);
    void prepare_view(scene::Camera const& camera, float aspect);
    // A dense draw index identifies a dirty light projection, independently
    // of its atlas slice or the number of scissor rectangles it will draw.
    std::span<CullingVolume const> prepare_updates(bool directional, bool local);
    void finish_frame(bool directional, bool local);
    void record_directional(ID3D12GraphicsCommandList& list, RenderScene const& scene, ID3D12PipelineState& pipeline,
                            ID3D12PipelineState& cascade_pipeline) const;
    void record_local(ID3D12GraphicsCommandList& list, RenderScene const& scene, ID3D12PipelineState& pipeline);

private:
    struct LocalUpdate {
        unsigned           slice;
        unsigned           view;
        LocalShadowRegions regions;
    };
    std::vector<CullingVolume>             volumes_;
    std::vector<LocalUpdate>               local_updates_;
    graphics::DescriptorHeap const&        dsvs_;
    LocalShadowMaps                        local_shadows_;
    DirectionalCascades                    cascades_;
    scene::Bounds                          bounds_{};
    unsigned const                         layer_budget_;
    Microsoft::WRL::ComPtr<ID3D12Resource> shadow_;
    DirectX::XMFLOAT4X4                    light_view_projection_{};
    DirectX::XMFLOAT4                      direction_to_light_{};
    bool                                   directional_ready_ = false;
    bool                                   local_ready_ = false;
    std::vector<std::uint64_t>             dirty_pages_;
    LocalShadowPageStats                   local_page_stats_;
};
} // namespace tajs::renderer
