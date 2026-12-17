#pragma once

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/renderer/visibility/indirect_draws.h"
#include "engine/renderer/shadows/shadow_stats.h"
#include "engine/scene/render_world.h"
#include "engine/scene/document.h"

#include <array>
#include <cstddef>
#include <span>
#include <type_traits>
#include <vector>

namespace tajs::renderer {
struct GeometryQueries;
class RenderScene;

struct DirectionalCascade {
    DirectX::XMFLOAT4X4 view_projection{};
    DirectX::XMFLOAT4   distances{}; // Split near/far, world-space texel width, depth span.
    DirectX::XMFLOAT4   view{};      // Camera forward, inverse shadow extent.
};
static_assert(sizeof(DirectionalCascade) == 96U);
static_assert(offsetof(DirectionalCascade, distances) == 64U);
static_assert(std::is_trivially_copyable_v<DirectionalCascade>);

inline constexpr unsigned directional_cascade_count = 4;
inline constexpr unsigned directional_cascade_extent = 1024;
using DirectionalCascadePlan = std::array<DirectionalCascade, directional_cascade_count>;

// Fits stable camera slices in XY and includes off-camera scene casters in depth.
DirectionalCascadePlan plan_directional_cascades(scene::Camera const& camera, float aspect, scene::Bounds const& bounds,
                                                 DirectX::XMFLOAT3 direction);

// Only valid, unchanged caster and light publications may supply cached maps.
bool retain_directional_coverage(DirectionalCascadePlan& next, unsigned index, DirectionalCascade const& cached,
                                 scene::Camera const& camera, float aspect);

inline constexpr unsigned directional_page_extent = 512;
inline constexpr unsigned directional_page_count = 4;

class DirectionalPages {
public:
    void prepare(scene::Camera const& camera, float aspect, scene::Bounds const& bounds, DirectX::XMFLOAT3 direction,
                 std::span<scene::EvaluatedStaticMeshSection const> receivers, bool complete, unsigned allowance);
    void invalidate(std::span<scene::Bounds const> casters = {});
    void finish();
    DirectionalPageStats                                   stats{};
    std::array<DirectionalCascade, directional_page_count> active{};
    std::array<bool, directional_page_count>               redraw{};

private:
    std::array<DirectionalCascade, directional_page_count> cached_{};
};

class DirectionalCascades {
public:
    DirectionalCascades(graphics::Device& graphics, graphics::DescriptorHeap const& srvs);
    void prepare(scene::Camera const& camera, float aspect, scene::Bounds const& bounds, DirectX::XMFLOAT3 direction,
                 RenderScene const& scene, bool detail, unsigned budget, unsigned reserved);
    void invalidate_pages(std::span<scene::Bounds const> casters = {}) { pages_.invalidate(casters); }
    DirectionalPageStats const& page_stats() const { return pages_.stats; }
    void begin_frame() { pages_.stats = {}; }
    void invalidate();
    bool ready() const;
    void append_dirty_views(std::vector<CullingVolume>& volumes);
    void record(ID3D12GraphicsCommandList& list, RenderScene const& scene, ID3D12PipelineState& pipeline, GeometryQueries* queries) const;
    void finish_update();

private:
    void allocate(bool detail);
    void write_depth_view() const;

    graphics::Device&                                                                      graphics_;
    graphics::DescriptorHeap const&                                                        srvs_;
    graphics::DescriptorHeap                                                               dsvs_;
    Microsoft::WRL::ComPtr<ID3D12Resource>                                                 depth_;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, graphics::CommandQueue::slot_count> metadata_;
    DirectionalCascadePlan                                                                 plan_{};
    std::array<bool, directional_cascade_count>                                            valid_{};
    std::array<unsigned, directional_cascade_count>                                        view_indices_{};
    DirectionalPages                                                                       pages_;
    bool                                                                                   page_storage_ = false;
    std::uint64_t                                                                          coverage_revision_ = 0;
    std::array<unsigned, directional_page_count>                                           page_views_{};
};
} // namespace tajs::renderer
