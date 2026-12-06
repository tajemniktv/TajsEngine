#include "engine/graphics/descriptors/descriptor_heap.h"

#include "engine/graphics/d3d12/device.h"

#include <stdexcept>

namespace tajs::graphics
    {
    DescriptorHeap::DescriptorHeap(
            ID3D12Device &              device,
            D3D12_DESCRIPTOR_HEAP_TYPE const type,
            unsigned const              count,
            D3D12_DESCRIPTOR_HEAP_FLAGS const flags,
            wchar_t const *             name,
            unsigned const              frame_versions
            )
        : device_(&device),
          type_(type),
          count_(count),
          shader_visible_((flags & D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE) != 0)
        {
        if (count == 0U)
            {
            throw std::invalid_argument("A descriptor heap must contain at least one slot.");
            }
        if (shader_visible_ && type != D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV &&
                type != D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER)
        {
            throw std::invalid_argument("Only resource and sampler descriptor heaps can be shader-visible.");
        }
        if (frame_versions != 0U && !shader_visible_)
            {
            throw std::invalid_argument("Descriptor heap versions require shader visibility.");
            }

        D3D12_DESCRIPTOR_HEAP_DESC const desc{
                .Type           = type,
                .NumDescriptors = count,
                .Flags          = frame_versions != 0U ? D3D12_DESCRIPTOR_HEAP_FLAG_NONE : flags,
                .NodeMask       = 0U
                };
        check(device . CreateDescriptorHeap(&desc, IID_PPV_ARGS(&heap_)), "Create descriptor heap");
        if (name != nullptr)
            {
            check(heap_ -> SetName(name), "Name descriptor heap");
            }
        increment_ = device . GetDescriptorHandleIncrementSize(type);
        cpu_start_ = heap_ -> GetCPUDescriptorHandleForHeapStart();
        if (frame_versions != 0U)
            {
            versions_ . resize(frame_versions);
            slot_revisions_ . resize(count);
            auto visible_desc    = desc;
            visible_desc . Flags = flags;
            for (auto & version : versions_)
                {
                check(device . CreateDescriptorHeap(&visible_desc, IID_PPV_ARGS(&version . heap)), "Create frame descriptor heap");
                if (name != nullptr)
                    {
                    check(version . heap -> SetName(name), "Name frame descriptor heap");
                    }
                }
            }
        if (versions_ . empty() && shader_visible_)
            {
            gpu_start_ = heap_ -> GetGPUDescriptorHandleForHeapStart();
            }
        }

    ID3D12DescriptorHeap * DescriptorHeap::native() const
        {
        return versions_ . empty() ? heap_ . Get() : versions_[version_slot_] . heap . Get();
        }

    void DescriptorHeap::begin_frame(unsigned const slot)
        {
        auto & [visible_heap, version_revision] = versions_ . at(slot);
        version_slot_  = slot;
        gpu_start_     = visible_heap -> GetGPUDescriptorHandleForHeapStart();
        if (version_revision == revision_)
            {
            return;
            }
        // Copy only populated runs changed since this slot last recorded a frame.
        auto const destination = visible_heap -> GetCPUDescriptorHandleForHeapStart() . ptr;
        unsigned   index       = 0U;
        while (index < count_)
            {
            if (slot_revisions_[index] <= version_revision)
                {
                ++index;
                continue;
                }
            auto const first = index++;
            while (index < count_ && slot_revisions_[index] > version_revision)
                {
                ++index;
                }
            auto const offset = static_cast <SIZE_T>(first) * increment_;
            device_ -> CopyDescriptorsSimple(index - first, {.ptr = destination + offset}, {.ptr = cpu_start_ . ptr + offset}, type_);
            }
        version_revision = revision_;
        }

    void DescriptorHeap::check_slot(unsigned const slot) const
        {
        if (heap_ == nullptr || slot >= count_)
            {
            throw std::out_of_range("Descriptor slot is outside its heap.");
            }
        }

    D3D12_CPU_DESCRIPTOR_HANDLE DescriptorHeap::cpu(unsigned const slot) const
        {
        check_slot(slot);
        if (!versions_ . empty())
            {
            slot_revisions_[slot] = ++revision_;
            }
        return {cpu_start_ . ptr + static_cast <SIZE_T>(slot) * increment_};
        }

    D3D12_GPU_DESCRIPTOR_HANDLE DescriptorHeap::gpu(unsigned const slot) const
        {
        check_slot(slot);
        if (!shader_visible_)
            {
            throw std::logic_error("A CPU-only descriptor heap does not have GPU handles.");
            }
        return {gpu_start_ . ptr + static_cast <UINT64>(slot) * increment_};
        }
    } // namespace tajs::graphics
