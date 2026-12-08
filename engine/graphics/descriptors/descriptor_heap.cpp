#include "engine/graphics/descriptors/descriptor_heap.h"

#include "engine/graphics/d3d12/device.h"

#include <stdexcept>
#include <utility>

namespace tajs::graphics {
DescriptorHeap::DescriptorHeap(ID3D12Device& device, D3D12_DESCRIPTOR_HEAP_TYPE const type, unsigned const count,
                               D3D12_DESCRIPTOR_HEAP_FLAGS const flags, wchar_t const* name, unsigned const frame_versions,
                               bool const gpu_publication)
    : device_(&device), type_(type), count_(count), shader_visible_((flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) != 0),
      gpu_publication_(gpu_publication && frame_versions > 1U), name_(name ? name : L"Frame descriptor heap") {
    if (count == 0U) {
        throw std::invalid_argument("A descriptor heap must contain at least one slot.");
    }
    if (shader_visible_ && type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV && type != D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) {
        throw std::invalid_argument("Only resource and sampler descriptor heaps can be shader-visible.");
    }
    if (frame_versions != 0U && !shader_visible_) {
        throw std::invalid_argument("Descriptor heap versions require shader visibility.");
    }

    D3D12_DESCRIPTOR_HEAP_DESC const desc{
        .Type = type, .NumDescriptors = count, .Flags = frame_versions != 0U ? D3D12_DESCRIPTOR_HEAP_FLAG_NONE : flags, .NodeMask = 0U};
    check(device.CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap_)), "Create descriptor heap");
    if (name != nullptr) {
        check(heap_->SetName(name), "Name descriptor heap");
    }
    increment_ = device.GetDescriptorHandleIncrementSize(type);
    cpu_start_ = heap_->GetCPUDescriptorHandleForHeapStart();
    if (frame_versions != 0U) {
        versions_.resize(frame_versions);
        slot_revisions_.resize(count);
        for (auto& version : versions_) {
            version.published = acquire_version();
        }
    }
    if (versions_.empty() && shader_visible_) {
        gpu_start_ = heap_->GetGPUDescriptorHandleForHeapStart();
    }
}

std::shared_ptr<DescriptorHeap::HeapVersion> DescriptorHeap::acquire_version() {
    for (auto const& candidate : heap_pool_) {
        if (candidate.use_count() == 1) {
            return candidate;
        }
    }
    auto result = std::make_shared<HeapVersion>();
    auto description = heap_->GetDesc();
    description.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    check(device_->CreateDescriptorHeap(&description, IID_PPV_ARGS(&result->heap)), "Create frame descriptor heap");
    check(result->heap->SetName(name_.c_str()), "Name frame descriptor heap");
    heap_pool_.push_back(result);
    return result;
}

ID3D12DescriptorHeap* DescriptorHeap::native() const {
    return versions_.empty() ? heap_.Get() : versions_[version_slot_].published->heap.Get();
}

void DescriptorHeap::begin_frame(unsigned const slot, ID3D12GraphicsCommandList* const list) {
    auto& version = versions_.at(slot);
    // The caller has retired this submission slot, so its earlier GPU copy has
    // consumed the source. Other slots may still be reading our published heap.
    version.copy_source.reset();
    std::shared_ptr<HeapVersion> previous;
    if (version.published->revision != revision_ && version.published.use_count() > 2) {
        previous = version.published;
        version.published = acquire_version();
    }
    auto& [visible_heap, version_revision] = *version.published;
    version_slot_ = slot;
    gpu_start_ = visible_heap->GetGPUDescriptorHandleForHeapStart();
    publication_stats_ = {};
    if (version_revision == revision_) {
        return;
    }

    std::shared_ptr<HeapVersion> source;
    if (gpu_publication_ && list != nullptr) {
        if (previous && previous->revision > version_revision) {
            source = std::move(previous);
        }
        for (auto const& candidate : versions_) {
            auto const& published = candidate.published;
            if (published->heap != visible_heap && published->revision > version_revision &&
                (source == nullptr || published->revision > source->revision)) {
                source = published;
            }
        }
    }
    Microsoft::WRL::ComPtr<ID3D12CommandListGpuCopyDescriptors> copies;
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList7>          barriers;
    if (source != nullptr) {
        check(list->QueryInterface(IID_PPV_ARGS(&copies)), "Query Tier 4 descriptor copy interface");
        check(list->QueryInterface(IID_PPV_ARGS(&barriers)), "Query descriptor heap barrier interface");
    }

    // Only descriptors newer than this slot are touched. Previously published
    // runs can travel GPU-to-GPU without repeatedly copying the CPU shadow.
    // A fence-safe destination can still be an older copy's source. The heap
    // snapshot above separates its CPU writes from all outstanding GPU readers.
    std::vector<D3D12_COPY_DESCRIPTORS_RANGE> ranges;
    auto const copied_on_gpu = [&](unsigned index) { return source != nullptr && slot_revisions_[index] <= source->revision; };
    auto const destination = visible_heap->GetCPUDescriptorHandleForHeapStart().ptr;
    unsigned   index = 0U;
    while (index < count_) {
        if (slot_revisions_[index] <= version_revision) {
            ++index;
            continue;
        }
        bool const gpu = copied_on_gpu(index);
        auto const first = index++;
        while (index < count_ && slot_revisions_[index] > version_revision && copied_on_gpu(index) == gpu) {
            ++index;
        }
        auto const offset = static_cast<SIZE_T>(first) * increment_;
        if (gpu) {
            ranges.push_back({.NumDescriptors = index - first,
                              .DestRangeStart = {.ptr = gpu_start_.ptr + offset},
                              .SrcRangeStart = {.ptr = source->heap->GetGPUDescriptorHandleForHeapStart().ptr + offset}});
            publication_stats_.gpu_descriptors += index - first;
        } else {
            device_->CopyDescriptorsSimple(index - first, {.ptr = destination + offset}, {.ptr = cpu_start_.ptr + offset}, type_);
            publication_stats_.cpu_descriptors += index - first;
        }
    }
    if (!ranges.empty()) {
        version.copy_source = source;
        auto const count = static_cast<UINT>(ranges.size());
        copies->CopyDescriptors(count, ranges.data(), type_);
        std::vector<D3D12_DESCRIPTOR_HEAP_BARRIER> completed;
        completed.reserve(ranges.size());
        for (auto const& range : ranges) {
            completed.push_back({.SyncBefore = D3D12_BARRIER_SYNC_COPY,
                                 .SyncAfter = D3D12_BARRIER_SYNC_DRAW | D3D12_BARRIER_SYNC_COMPUTE_SHADING,
                                 .AccessBefore = D3D12_BARRIER_ACCESS_COPY_DEST,
                                 .AccessAfter = D3D12_BARRIER_ACCESS_COMMON,
                                 .BaseDescriptor = range.DestRangeStart,
                                 .NumDescriptors = range.NumDescriptors});
        }
        D3D12_BARRIER_GROUP const group{
            .Type = D3D12_BARRIER_TYPE_DESCRIPTOR_HEAP, .NumBarriers = count, .pDescriptorHeapBarriers = completed.data()};
        barriers->Barrier(1U, &group);
        publication_stats_.gpu_ranges = count;
    }
    version_revision = revision_;
}

void DescriptorHeap::check_slot(unsigned const slot) const {
    if (heap_ == nullptr || slot >= count_) {
        throw std::out_of_range("Descriptor slot is outside its heap.");
    }
}

D3D12_CPU_DESCRIPTOR_HANDLE DescriptorHeap::cpu(unsigned const slot) const {
    check_slot(slot);
    if (!versions_.empty()) {
        slot_revisions_[slot] = ++revision_;
    }
    return {cpu_start_.ptr + static_cast<SIZE_T>(slot) * increment_};
}

D3D12_GPU_DESCRIPTOR_HANDLE DescriptorHeap::gpu(unsigned const slot) const {
    check_slot(slot);
    if (!shader_visible_) {
        throw std::logic_error("A CPU-only descriptor heap does not have GPU handles.");
    }
    return {gpu_start_.ptr + static_cast<UINT64>(slot) * increment_};
}
} // namespace tajs::graphics
