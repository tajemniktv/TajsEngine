#pragma once

#include "engine/graphics/synchronization/fence.h"

#include <array>
#include <deque>
#include <span>
#include <vector>

namespace tajs::graphics
    {
    class CommandQueue
        {
        public:
            explicit CommandQueue(ID3D12Device & device);

            [[nodiscard]] ID3D12CommandQueue &        native() const { return *queue_ . Get(); }
            [[nodiscard]] std::uint64_t               timestamp_frequency() const;
            ID3D12GraphicsCommandList & begin();
            ID3D12GraphicsCommandList * try_begin();
            [[nodiscard]] ID3D12GraphicsCommandList & recording_list() const;
            void                        execute();
            static constexpr unsigned   slot_count = 3;
            [[nodiscard]] unsigned                    slot() const { return slot_; }
            void                        prepare_slot();
            void                        keep_alive(std::span <ID3D12Resource *const> resources);
            void                        defer_release(std::span <ID3D12Resource *const> resources);
            [[nodiscard]] std::size_t                 retired_resource_count() const;
            void                        retire(bool wait);
            [[nodiscard]] std::uint64_t               last_submission() const { return fence_ . latest(); }
            [[nodiscard]] bool                        submission_complete(std::uint64_t const submission) const { return fence_ . completed() >= submission; }
            [[nodiscard]] bool                        all_complete() const;
            void                        wait_idle();

        private:
            enum class State { Idle, Recording, Submitted, Failed };

            void collect_retired();

            Microsoft::WRL::ComPtr <ID3D12CommandQueue> queue_;

            struct SubmissionSlot
                {
                Microsoft::WRL::ComPtr <ID3D12CommandAllocator>       allocator;
                Microsoft::WRL::ComPtr <ID3D12GraphicsCommandList>    list;
                std::vector <Microsoft::WRL::ComPtr <ID3D12Resource>> resources;
                std::uint64_t                                         fence = 0;
                };

            struct RetiredBatch
                {
                std::uint64_t                                         fence;
                std::vector <Microsoft::WRL::ComPtr <ID3D12Resource>> resources;
                };

            std::array <SubmissionSlot, slot_count> slots_;
            std::deque <RetiredBatch>               retired_;
            unsigned                                slot_     = 0;
            bool                                    prepared_ = false;
            Fence                                   fence_;
            State                                   state_ = State::Idle;
        };
    } // namespace tajs::graphics
