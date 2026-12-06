#include "engine/graphics/commands/command_queue.h"

#include "engine/graphics/d3d12/device.h"

#include <stdexcept>

namespace tajs::graphics
    {
    CommandQueue::CommandQueue(ID3D12Device & device) : fence_(device)
        {
        constexpr auto                 type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        constexpr D3D12_COMMAND_QUEUE_DESC queue_desc{
                .Type = type,
                .Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL,
                .Flags = D3D12_COMMAND_QUEUE_FLAG_NONE,
                .NodeMask = 0U
                };
        check(device . CreateCommandQueue(&queue_desc, IID_PPV_ARGS(&queue_)), "Create graphics queue");
        check(queue_ -> SetName(L"Direct graphics queue"), "Name graphics queue");
        for (auto & slot : slots_)
            {
            check(device . CreateCommandAllocator(type, IID_PPV_ARGS(&slot . allocator)), "Create command allocator");
            check(
                  device . CreateCommandList(0U, type, slot . allocator . Get(), nullptr, IID_PPV_ARGS(&slot . list)),
                  "Create command list"
                 );
            check(slot . list -> SetName(L"Direct graphics command list"), "Name graphics command list");
            check(slot . list -> Close(), "Close initial command list");
            }
        }

    std::uint64_t CommandQueue::timestamp_frequency() const
        {
        UINT64 frequency = 0U;
        check(queue_ -> GetTimestampFrequency(&frequency), "Get graphics timestamp frequency");
        return frequency;
        }

    void CommandQueue::prepare_slot()
        {
        if (state_ != State::Idle)
            {
            throw std::logic_error("The graphics queue cannot start a new command list.");
            }
        if (prepared_)
            {
            return;
            }
        auto & slot = slots_[slot_];
        fence_ . wait(slot . fence);
        slot . fence = 0U;
        slot . resources . clear();
        collect_retired();
        prepared_ = true;
        }

    void CommandQueue::keep_alive(std::span <ID3D12Resource *const> const resources)
        {
        if (state_ != State::Recording)
            {
            prepare_slot();
            }
        auto & kept = slots_[slot_] . resources;
        kept . reserve(kept . size() + resources . size());
        for (auto * resource : resources)
            {
            if (resource != nullptr)
                {
                static_cast <void>(kept . emplace_back(resource));
                }
            }
        }

    void CommandQueue::defer_release(std::span <ID3D12Resource *const> const resources)
        {
        if (state_ == State::Recording)
            {
            // The direct queue executes in order. This slot's fence also covers earlier uses.
            keep_alive(resources);
            return;
            }
        if (state_ != State::Idle)
            {
            throw std::logic_error("Cannot retire resources during command submission.");
            }
        collect_retired();
        auto const fence = fence_ . latest();
        if (resources . empty() || fence_ . completed() >= fence)
            {
            return;
            }
        if (retired_ . empty() || retired_ . back() . fence != fence)
            {
            retired_ . push_back({.fence = fence, .resources = {}});
            }
        auto & kept = retired_ . back() . resources;
        kept . reserve(kept . size() + resources . size());
        for (auto * resource : resources)
            {
            if (resource != nullptr)
                {
                static_cast <void>(kept . emplace_back(resource));
                }
            }
        }

    std::size_t CommandQueue::retired_resource_count() const
        {
        std::size_t count = 0U;
        for (auto const & batch : retired_)
            {
            count += batch . resources . size();
            }
        return count;
        }

    void CommandQueue::collect_retired()
        {
        auto const completed = fence_ . completed();
        while (!retired_ . empty() && retired_ . front() . fence <= completed)
            {
            retired_ . pop_front();
            }
        }

    ID3D12GraphicsCommandList & CommandQueue::begin()
        {
        prepare_slot();
        auto const & slot = slots_[slot_];
        state_      = State::Failed;
        check(slot . allocator -> Reset(), "Reset command allocator");
        check(slot . list -> Reset(slot . allocator . Get(), nullptr), "Reset command list");
        state_ = State::Recording;
        return *slot . list . Get();
        }

    ID3D12GraphicsCommandList * CommandQueue::try_begin()
        {
        if (state_ != State::Idle)
            {
            throw std::logic_error("The graphics queue cannot start a new command list.");
            }
        if (fence_ . completed() < slots_[slot_] . fence)
            {
            return nullptr;
            }
        return &begin();
        }

    ID3D12GraphicsCommandList & CommandQueue::recording_list() const
        {
        if (state_ != State::Recording)
            {
            throw std::logic_error("The graphics command list is not recording.");
            }
        return *slots_[slot_] . list . Get();
        }

    void CommandQueue::execute()
        {
        auto & list = recording_list();
        state_      = State::Failed;
        check(list . Close(), "Close command list");
        ID3D12CommandList * const command_list = &list;
        queue_ -> ExecuteCommandLists(1U, &command_list);
        state_ = State::Submitted;
        }

    void CommandQueue::retire(bool const wait)
        {
        if (state_ != State::Submitted)
            {
            throw std::logic_error("There is no submitted graphics command list to retire.");
            }
        state_                = State::Failed;
        slots_[slot_] . fence = fence_ . signal(*queue_ . Get());
        slot_                 = (slot_ + 1U) % slot_count;
        prepared_             = false;
        state_                = State::Idle;
        if (wait)
            {
            wait_idle();
            }
        }

    bool CommandQueue::all_complete() const
        {
        if (state_ != State::Idle)
            {
            throw std::logic_error("Completion queries require a closed graphics command list.");
            }
        return submission_complete(last_submission());
        }

    void CommandQueue::wait_idle()
        {
        fence_ . wait(fence_ . latest());
        for (auto & slot : slots_)
            {
            if (slot . fence != 0U)
                {
                slot . resources . clear();
                slot . fence = 0U;
                }
            }
        collect_retired();
        }
    } // namespace tajs::graphics
