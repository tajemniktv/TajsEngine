#include "engine/renderer/indirect/secondary_cache.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/indirect/indirect_work.h"

#include <cstring>
#include <stdexcept>
#include <wrl/client.h>

namespace tajs::renderer {
using graphics::Device;
namespace {
constexpr unsigned header_bytes = 64U;
constexpr unsigned entry_bytes = 64U;
constexpr unsigned rays_per_probe = probe_ray_count;
constexpr unsigned probe_bytes = rays_per_probe * sizeof(SecondaryProbeHit);
constexpr unsigned maximum_records = scene::RenderSettings::max_probe_updates_per_frame * probe_bytes;
static_assert(sizeof(SecondaryProbeHit) == 16U);
static_assert(2U * sizeof(SecondaryEvents) == header_bytes);
}

struct SecondaryCache::Storage {
    Microsoft::WRL::ComPtr<ID3D12Resource> table, zeros;
    unsigned                               entries, bank_bytes, reset_bytes;
    bool                                   measure;
};

bool SecondaryCache::prepare(Device& device, SecondaryTrial const& trial) {
    if (storage_ && storage_->entries == trial.entries && storage_->measure == trial.measure) {
        return true;
    }
    reset();
    auto next = std::make_shared<Storage>();
    next->entries = trial.entries;
    next->measure = trial.measure;
    next->reset_bytes = header_bytes + 4U * trial.entries;
    next->bank_bytes = next->reset_bytes + entry_bytes * trial.entries;
    auto const bytes = 2U * next->bank_bytes + (trial.measure ? maximum_records : 0U);
    auto const desc = graphics::buffer_description(bytes, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    next->table = graphics::create_optional_resource(device, desc, D3D12_RESOURCE_STATE_COMMON, L"Secondary direct radiance",
                                                     graphics::MemorySubsystem::IndirectLighting);
    if (!next->table) {
        return false;
    }
    // Clear just the counters and claims. Unclaimed payloads are never read.
    next->zeros = graphics::create_buffer(device.native(), next->reset_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                          L"Secondary bank reset", graphics::MemorySubsystem::Upload);
    void*                 data = nullptr;
    constexpr D3D12_RANGE no_read{0, 0};
    graphics::check(next->zeros->Map(0, &no_read, &data), "Map secondary reset");
    std::memset(data, 0, next->reset_bytes);
    D3D12_RANGE const written{0, next->reset_bytes};
    next->zeros->Unmap(0, &written);
    storage_ = std::move(next);
    return true;
}

void SecondaryCache::reset() {
    storage_.reset();
    bank_ = 0;
    frame_ = revision_ = 0;
    previous_valid_ = false;
}

unsigned SecondaryCache::controls(SecondaryTrial const& trial, std::uint64_t revision, std::uint64_t preceding) const {
    bool const previous = frame_ != 0 && frame_ == preceding && revision_ == revision;
    return bank_ | (previous ? 2U : 0U) | (trial.measure ? 4U : 0U) | (trial.reduce_normals ? 8U : 0U);
}

void SecondaryCache::begin(Device& device, ID3D12GraphicsCommandList& list, unsigned const controls) {
    device.retain_recording_owner(storage_);
    previous_valid_ = (controls & 2U) != 0U;
    auto& table = *storage_->table.Get();
    Device::transition(list, table, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
    list.CopyBufferRegion(&table, bank_ * storage_->bank_bytes, storage_->zeros.Get(), 0, storage_->reset_bytes);
    Device::transition(list, table, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
}

void SecondaryCache::bind(ID3D12GraphicsCommandList& list, bool order_writes) const {
    // Reflections may contend with fresh probe fills for the same claim.
    if (order_writes) {
        D3D12_RESOURCE_BARRIER barrier{};
        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        barrier.UAV.pResource = storage_->table.Get();
        list.ResourceBarrier(1, &barrier);
    }
    list.SetGraphicsRootUnorderedAccessView(frame_layout::ray_diagnostics_root, storage_->table->GetGPUVirtualAddress());
}

void SecondaryCache::finish(ID3D12GraphicsCommandList& list, std::uint64_t revision, std::uint64_t frame) {
    Device::transition(list, *storage_->table.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    bank_ ^= 1U;
    revision_ = revision;
    frame_ = frame;
}

SecondaryMeasurements SecondaryCache::capture(Device& device, unsigned probe_updates) const {
    if (!storage_ || !storage_->measure || !frame_ || probe_updates > scene::RenderSettings::max_probe_updates_per_frame) {
        throw std::logic_error("A completed secondary measurement is required.");
    }
    SecondaryMeasurements result{};
    result.previous_valid = previous_valid_;
    result.device_bytes = storage_->table->GetDesc().Width;
    result.reset_bytes = storage_->reset_bytes;
    result.hits.resize(probe_updates * rays_per_probe);
    auto const bytes = header_bytes + probe_bytes * probe_updates;
    auto       readback = graphics::create_buffer(device.native(), bytes, D3D12_HEAP_TYPE_READBACK, D3D12_RESOURCE_STATE_COPY_DEST,
                                                  L"Secondary measurements", graphics::MemorySubsystem::Diagnostics);
    auto&      list = device.begin();
    auto&      table = *storage_->table.Get();
    Device::transition(list, table, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list.CopyBufferRegion(readback.Get(), 0, &table, (1U - bank_) * storage_->bank_bytes, header_bytes);
    if (probe_updates) {
        list.CopyBufferRegion(readback.Get(), header_bytes, &table, 2U * storage_->bank_bytes, probe_bytes * probe_updates);
    }
    Device::transition(list, table, D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    device.submit(true);
    D3D12_RANGE const range{0, bytes};
    void*             data = nullptr;
    graphics::check(readback->Map(0, &range, &data), "Map secondary measurements");
    auto const* base = static_cast<std::byte const*>(data);
    std::memcpy(&result.diffuse, base, sizeof(SecondaryEvents));
    std::memcpy(&result.glossy, base + sizeof(SecondaryEvents), sizeof(SecondaryEvents));
    if (probe_updates) {
        std::memcpy(result.hits.data(), base + header_bytes, probe_bytes * probe_updates);
    }
    constexpr D3D12_RANGE none{0, 0};
    readback->Unmap(0, &none);
    return result;
}
} // namespace tajs::renderer
