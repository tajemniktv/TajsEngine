#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/commands/command_queue.h"
#include "engine/renderer/indirect/probe_updates.h"
#include "engine/scene/document.h"

#include <array>

namespace tajs::graphics {
class Device;
}

namespace tajs::renderer {
class DiffuseProbes {
public:
    DiffuseProbes(graphics::Device& graphics, graphics::DescriptorHeap const& rtvs, graphics::DescriptorHeap const& srvs);

    // One fixed atlas per view. A denial must leave CPU residency and the
    // slot's uploads untouched. Existing neighborhoods survive idle frames.
    [[nodiscard]] bool admit_atlas();
    // Prepare after the command slot's fence has completed and before its SRV snapshot.
    [[nodiscard]] bool prepare(DirectX::XMFLOAT3 camera, float spacing, float radius, unsigned budget = 64U);
    void record(ID3D12GraphicsCommandList& list, ID3D12PipelineState& pipeline) const;
    void invalidate() { updates_.invalidate(); }
    void invalidate(std::span<scene::Bounds const> bounds, float shadow_range);
    void finish_update() { updates_.finish_update(); }
    [[nodiscard]] IndirectWork work(bool geometry) const { return updates_.work(geometry); }
    [[nodiscard]] bool needs_update() const { return updates_.needs_update(); }
    [[nodiscard]] unsigned pending_count() const { return updates_.pending_count(); }
    [[nodiscard]] DirectX::XMFLOAT4 const& origin_spacing() const { return probe_origin_spacing_; }
    [[nodiscard]] std::array<std::uint32_t, 3> const& dimensions() const { return probe_dimensions_; }
    [[nodiscard]] float radius() const { return updates_.radius(); }

private:
    graphics::Device&                      graphics_;
    graphics::DescriptorHeap const &       rtvs_, &srvs_;
    Microsoft::WRL::ComPtr<ID3D12Resource> probe_atlas_;
    struct UploadSlot {
        Microsoft::WRL::ComPtr<ID3D12Resource> metadata;
        Microsoft::WRL::ComPtr<ID3D12Resource> requests;
    };
    std::array<UploadSlot, graphics::CommandQueue::slot_count> uploads_;
    ProbeUpdates                                               updates_;
    DirectX::XMFLOAT4                                          probe_origin_spacing_{};
    std::array<std::uint32_t, 3>                               probe_dimensions_{};
};
} // namespace tajs::renderer
