#include "engine/renderer/diagnostics/gpu_detail.h"
#include "engine/renderer/indirect/diffuse_probes.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/frame_layout.h"

#include <algorithm>
#include <cstring>
#include <span>

namespace tajs::renderer {
using namespace DirectX;
using namespace frame_layout;
using graphics::create_buffer;
using graphics::Device;

namespace {
void upload_records(ID3D12Resource& buffer, std::span<std::byte const> const bytes) {
    if (bytes.empty()) {
        return;
    }
    void*                 destination = nullptr;
    constexpr D3D12_RANGE no_reads{0U, 0U};
    graphics::check(buffer.Map(0U, &no_reads, &destination), "Map diffuse probe requests");
    std::memcpy(destination, bytes.data(), bytes.size());
    D3D12_RANGE const written{0U, bytes.size()};
    buffer.Unmap(0U, &written);
}
} // namespace

DiffuseProbes::DiffuseProbes(Device& graphics, graphics::DescriptorHeap const& rtvs, graphics::DescriptorHeap const& srvs)
    : graphics_(graphics), rtvs_(rtvs), srvs_(srvs) {
    structured_view(graphics_.native(), nullptr, 1U, graphics::d3d_uint<sizeof(ProbeStamp)>(), srvs_.cpu(probe_metadata_srv));
    structured_view(graphics_.native(), nullptr, 1U, graphics::d3d_uint<sizeof(ProbeUpdate)>(), srvs_.cpu(probe_updates_srv));
}

bool DiffuseProbes::admit_atlas() {
    if (probe_atlas_) {
        return true;
    }
    constexpr auto                clear = color_clear(lighting_format, empty_background);
    constexpr D3D12_RESOURCE_DESC description{.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                                              .Alignment = 0,
                                              .Width = probe_atlas_width,
                                              .Height = probe_atlas_height,
                                              .DepthOrArraySize = 1U,
                                              .MipLevels = 1U,
                                              .Format = lighting_format,
                                              .SampleDesc = {.Count = 1U, .Quality = 0U},
                                              .Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                                              .Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET};
    probe_atlas_ =
        graphics::create_optional_resource(graphics_, description, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                                           L"Camera diffuse probe cache", graphics::MemorySubsystem::IndirectLighting, nullptr, &clear);
    if (!probe_atlas_) {
        return false;
    }
    auto& device = graphics_.native();
    device.CreateRenderTargetView(probe_atlas_.Get(), nullptr, rtvs_.cpu(probe_rtv));
    shader_view(device, *probe_atlas_.Get(), lighting_format, srvs_.cpu(probe_atlas_srv));
    return true;
}

bool DiffuseProbes::prepare(XMFLOAT3 const camera, float const spacing, float const radius, unsigned const budget) {
    if (!probe_atlas_ || !updates_.prepare({camera.x, camera.y, camera.z}, spacing, radius, budget)) {
        return false;
    }
    auto& device = graphics_.native();
    auto& slot = uploads_.at(graphics_.command_slot());
    if (slot.metadata == nullptr) {
        slot.metadata =
            create_buffer(device, (probe_cell_count + 1U) * sizeof(ProbeStamp), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                          L"Diffuse probe cell stamps", graphics::MemorySubsystem::IndirectLighting);
    }
    if (slot.requests == nullptr) {
        slot.requests =
            create_buffer(device, probe_cells_per_volume * sizeof(ProbeUpdate), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                          L"Diffuse probe update batch", graphics::MemorySubsystem::IndirectLighting);
    }
    auto const metadata = updates_.metadata();
    auto const requests = updates_.requests();
    upload_records(*slot.metadata.Get(), std::as_bytes(std::span(metadata)));
    upload_records(*slot.requests.Get(), std::as_bytes(requests));
    structured_view(device, slot.metadata.Get(), probe_cell_count + 1U, graphics::d3d_uint<sizeof(ProbeStamp)>(),
                    srvs_.cpu(probe_metadata_srv));
    structured_view(device, slot.requests.Get(), std::max(1U, static_cast<unsigned>(requests.size())),
                    graphics::d3d_uint<sizeof(ProbeUpdate)>(), srvs_.cpu(probe_updates_srv));

    auto const origin = updates_.origin_spacing();
    probe_origin_spacing_ = {origin[0], origin[1], origin[2], origin[3]};
    probe_dimensions_ = {probe_grid_side, probe_grid_side, probe_grid_side};
    return true;
}

void DiffuseProbes::invalidate(std::span<scene::Bounds const> const bounds, float const shadow_range) {
    // Scene publication has already committed. Invalidation must not allocate and
    // fail after the scene changed, since retrying that publication can be a no-op.
    std::array<ProbeBounds, 32U> regions{};
    unsigned                     count = 0U;
    for (auto const& bound : bounds) {
        regions[count++] = {{bound.min.x, bound.min.y, bound.min.z}, {bound.max.x, bound.max.y, bound.max.z}};
        if (count == regions.size()) {
            updates_.invalidate(regions, shadow_range);
            count = 0U;
        }
    }
    updates_.invalidate(std::span(regions).first(count), shadow_range);
}

void DiffuseProbes::record(ID3D12GraphicsCommandList& list, ID3D12PipelineState& pipeline) const {
    if (!updates_.needs_update()) {
        return;
    }
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto target_state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    Device::transition(list, *probe_atlas_.Get(), sampled, target_state);
    viewport(list, probe_atlas_width, probe_atlas_height);
    auto const view = rtvs_.cpu(probe_rtv);
    list.OMSetRenderTargets(1U, &view, FALSE, nullptr);
    list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(ray_nodes_srv));
    list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
    list.SetPipelineState(&pipeline);
    {
        auto const detail = gpu_detail(list, "Probe updates");
        list.DrawInstanced(6U, static_cast<UINT>(updates_.requests().size()), 0U, 0U);
    }
    Device::transition(list, *probe_atlas_.Get(), target_state, sampled);
}
} // namespace tajs::renderer
