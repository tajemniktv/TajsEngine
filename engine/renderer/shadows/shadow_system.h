#pragma once

#include "engine/renderer/shadows/local_shadow_maps.h"
#include "engine/renderer/shadows/directional_cascades.h"
#include "engine/renderer/shadows/shadow_stats.h"
#include "engine/scene/document.h"

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <span>
#include <vector>

namespace tajs::renderer {
struct GeometryQueries;
class RenderScene;

// One update unit is one projection, even for a point light's six faces.
// Each selected projection records at most four rectangular redraws.
struct LocalShadowOwner {
    scene::EntityId light = 0;
    unsigned        face = 0;
    bool operator==(LocalShadowOwner const&) const = default;
};

// One bit per physical atlas slice. Both arrays mirror uint4[16] in Frame.
// A deferred slice cannot participate in filtering until all dirty pages
// have been updated. A missing slice also lacks an admitted fallback ray.
struct LocalShadowCoverage {
    static constexpr unsigned        words = LocalShadowMaps::max_layers / 32U;
    std::array<std::uint32_t, words> deferred{};
    std::array<std::uint32_t, words> missing{};
    bool operator==(LocalShadowCoverage const&) const = default;
};
static_assert(sizeof(LocalShadowCoverage) == 512U);

class LocalShadowScheduler {
public:
    static constexpr unsigned max_ray_views = 8;
    void prepare(std::span<LocalShadowOwner const> owners, std::span<std::uint64_t const> masks, unsigned directional, unsigned budget,
                 bool deferred_view_rays, LocalShadowPageStats& stats);
    void finish();
    std::span<LocalShadowRequest const> requests() const { return requests_; }
    LocalShadowCoverage const& coverage() const { return coverage_; }

private:
    std::vector<LocalShadowRequest> requests_;
    std::vector<LocalShadowRequest> waiting_;
    LocalShadowCoverage             coverage_{};
};

class ShadowSystem {
public:
    ShadowSystem(graphics::Device& graphics, graphics::DescriptorHeap const& dsvs, graphics::DescriptorHeap const& srvs);

    unsigned layer_budget() const { return layer_budget_; }
    LocalShadowMaps& local_maps() { return local_shadows_; }
    DirectX::XMFLOAT4X4 const& light_view_projection() const { return light_view_projection_; }
    DirectX::XMFLOAT4 const& direction_to_light() const { return direction_to_light_; }
    bool directional_ready() const { return directional_ready_ && cascades_.ready() && !interrupted_->load(); }
    ID3D12Resource* directional_base_map() const { return directional_ready_ && !interrupted_->load() ? shadow_.Get() : nullptr; }
    bool local_ready() const { return local_ready_ && !interrupted_->load(); }
    bool has_shadow_casting_sun() const { return sun_enabled_; }
    bool has_local_views() const { return !local_shadows_.matrices().empty(); }

    bool tracks_local_pages() const { return !dirty_pages_.empty(); }
    LocalShadowPageStats const& local_page_stats() const { return local_page_stats_; }
    std::span<LocalShadowRequest const> local_schedule() const { return scheduler_.requests(); }
    LocalShadowCoverage const& local_coverage() const { return scheduler_.coverage(); }
    void begin_frame(bool paged_local_shadows, bool uses_local_maps);
    void publish(scene::Bounds const& bounds, DirectX::XMFLOAT3 direction, float clip_near, bool casters_changed, bool local_views_changed,
                 std::span<scene::Bounds const> changed_casters, std::span<AnalyticLight const> lights,
                 std::span<scene::EvaluatedLight const> sources, bool animated);
    void prepare_view(scene::Camera const& camera, float aspect, RenderScene const& scene, bool detail, unsigned budget, bool local);
    DirectionalPageStats const& directional_page_stats() const { return cascades_.page_stats(); }
    // A dense draw index identifies a dirty light projection, independently
    // of its atlas slice or the number of scissor rectangles it will draw.
    void resolve_local_cuts(unsigned indirect_views);
    std::span<CullingVolume const> prepare_updates(bool directional, bool local, unsigned budget = 0, bool deferred_view_rays = false);
    void finish_frame(bool directional, bool local);
    void record_directional(ID3D12GraphicsCommandList& list, RenderScene const& scene, ID3D12PipelineState& pipeline,
                            ID3D12PipelineState& cascade_pipeline, GeometryQueries* queries) const;
    void record_local(ID3D12GraphicsCommandList& list, RenderScene const& scene, ID3D12PipelineState& pipeline, GeometryQueries* queries);

private:
    struct LocalUpdate {
        unsigned                  slice;
        unsigned                  view;
        std::optional<D3D12_RECT> region;
        bool                      indirect = false;
    };
    std::vector<bool>                      indirect_slices_;
    std::vector<CullingVolume>             volumes_;
    std::vector<LocalUpdate>               local_updates_;
    graphics::Device&                      graphics_;
    graphics::DescriptorHeap const&        dsvs_;
    graphics::DescriptorHeap const&        srvs_;
    LocalShadowMaps                        local_shadows_;
    DirectionalCascades                    cascades_;
    scene::Bounds                          bounds_{};
    unsigned const                         layer_budget_;
    Microsoft::WRL::ComPtr<ID3D12Resource> shadow_;
    DirectX::XMFLOAT4X4                    light_view_projection_{};
    DirectX::XMFLOAT4                      direction_to_light_{};
    bool                                   directional_ready_ = false;
    bool                                   local_ready_ = false;
    bool                                   animated_ = false;
    std::vector<DirectX::XMFLOAT4X4>       animated_projections_;
    std::vector<std::uint64_t>             dirty_pages_;
    LocalShadowPageStats                   local_page_stats_;
    std::vector<LocalShadowOwner>          local_owners_;
    LocalShadowScheduler                   scheduler_;
    scene::EntityId                        sun_id_ = 0;
    bool                                   sun_enabled_ = false;
    std::shared_ptr<std::atomic_bool>      interrupted_ = std::make_shared<std::atomic_bool>(false);
};
} // namespace tajs::renderer
