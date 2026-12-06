#pragma once

#include "engine/graphics/commands/command_queue.h"
#include "engine/graphics/presentation/swap_chain.h"

#include <d3d12.h>
#include <d3d12sdklayers.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <vector>

namespace tajs::graphics
    {
    void check(HRESULT result, char const * operation);

    template <std::size_t Value>
    consteval UINT d3d_uint()
        {
        static_assert(Value <= std::numeric_limits <UINT>::max());
        return static_cast <UINT>(Value);
        }

    struct VideoMemoryBudget
        {
        std::uint64_t budget_bytes;
        std::uint64_t usage_bytes;
        std::uint64_t available_for_reservation_bytes;
        std::uint64_t reserved_bytes;
        };

    struct UploadStagingStats
        {
        std::uint64_t staged_bytes            = 0;
        std::uint64_t reusable_capacity_bytes = 0;
        std::uint64_t reusable_allocations    = 0;
        std::uint64_t reuses                  = 0;
        std::uint64_t transient_allocations   = 0;
        std::size_t   deferred_resources      = 0;
        };

    class Device
        {
        public:
            static constexpr DXGI_FORMAT color_format = DXGI_FORMAT_R8G8B8A8_UNORM;

            Device(HWND window, bool warp, bool validation);
            ~Device();
            Device(Device const &)             = delete;
            Device & operator=(Device const &) = delete;

            ID3D12Device &                    native() const { return *device_ . Get(); }
            std::uint64_t                     timestamp_frequency() const;
            std::optional <VideoMemoryBudget> video_memory_budget(
                    DXGI_MEMORY_SEGMENT_GROUP segment = DXGI_MEMORY_SEGMENT_GROUP_LOCAL
                    ) const;
            ID3D12GraphicsCommandList & begin();
            // Checks the direct queue slot fence without waiting. The host owns DXGI presentation pacing.
            ID3D12GraphicsCommandList * try_begin_frame();
            ID3D12GraphicsCommandList & recording_list() const { return commands_ -> recording_list(); }
            void submit(bool present_frame = false, bool wait = true);
            std::uint64_t last_submission() const { return commands_ -> last_submission(); }
            bool submission_complete(std::uint64_t const submission) const { return commands_ -> submission_complete(submission); }
            void wait_idle();
            void enqueue_wait(ID3D12Fence & fence, std::uint64_t value);
            unsigned command_slot() const { return commands_ -> slot(); }
            void resize_swap_chain(unsigned width, unsigned height);
            bool try_resize_swap_chain(unsigned width, unsigned height);
            SIZE back_buffer_size() const { return swap_chain_ ? swap_chain_ -> size() : SIZE{}; }
            // Borrowed from the swap chain. Window hosts wait before starting each presented frame.
            HANDLE frame_ready_event() const;
            void set_vsync(bool const enabled) { vsync_ = enabled; }
            // Bracket composition in the active list. The host binds and clears the returned RTV.
            D3D12_CPU_DESCRIPTOR_HANDLE begin_back_buffer();
            void end_back_buffer();
            void copy_to_back_buffer(ID3D12Resource & image);

            Microsoft::WRL::ComPtr <ID3D12Resource> upload(std::span <std::byte const> bytes) const;
            // Reserve a single upload arena for the next submission. Reuse waits only for that slot.
            Microsoft::WRL::ComPtr <ID3D12Resource> stage_upload(std::uint64_t bytes);
            void                                    retain_upload_targets(std::span <ID3D12Resource *const> resources);
            void                                    defer_release(std::span <ID3D12Resource *const> resources);
            UploadStagingStats                      upload_staging_stats() const;
            std::vector <std::uint8_t>              read_rgba(
                    ID3D12Resource &      image,
                    D3D12_RESOURCE_STATES current_state = D3D12_RESOURCE_STATE_COPY_SOURCE
                    );
            // Returns tightly packed rows from the base mip of a single-plane uncompressed texture.
            std::vector <std::uint8_t> read_texture_2d(ID3D12Resource & image, D3D12_RESOURCE_STATES current_state);

            static void transition(
                    ID3D12GraphicsCommandList & list,
                    ID3D12Resource &            resource,
                    D3D12_RESOURCE_STATES       before,
                    D3D12_RESOURCE_STATES       after
                    );

        private:
            void validate(bool clear);

            Microsoft::WRL::ComPtr <ID3D12Device>                                          device_;
            Microsoft::WRL::ComPtr <IDXGIAdapter3>                                         adapter_;
            Microsoft::WRL::ComPtr <ID3D12InfoQueue>                                       info_;
            UINT64                                                                         validation_cursor_     = 0;
            bool                                                                           vsync_                 = true;
            bool                                                                           back_buffer_recording_ = false;
            std::optional <CommandQueue>                                                   commands_;
            std::optional <SwapChain>                                                      swap_chain_;
            std::array <Microsoft::WRL::ComPtr <ID3D12Resource>, CommandQueue::slot_count> staging_;
            UploadStagingStats                                                             staging_stats_;
        };
    } // namespace tajs::graphics
