#include "engine/graphics/d3d12/device.h"
#include "engine/core/log.h"
#include "engine/graphics/diagnostics/device_removed.h"
#include "engine/graphics/resources/resource.h"

#include <d3d12sdklayers.h>

#include <algorithm>
#include <bit>
#include <format>
#include <stdexcept>

namespace tajs::graphics
    {
    namespace
        {
        using Microsoft::WRL::ComPtr;
        }

    void check(HRESULT const result, char const * operation)
        {
        if (FAILED(result))
            {
            auto const message = std::format("{} failed (HRESULT 0x{:08X}).", operation, static_cast <unsigned>(result));
            core::log(core::LogLevel::Error, "d3d12", message);
            throw std::runtime_error(message);
            }
        }

    Device::Device(HWND window, bool const warp, bool const validation)
        {
        bool debug_layer         = false;
        bool request_debug_layer = validation;
#ifdef TAJS_D3D12_DEBUG_LAYER_DEFAULT
        request_debug_layer = true;
#endif
        if (request_debug_layer)
            {
            ComPtr <ID3D12Debug1> debug;
            HRESULT const         result = D3D12GetDebugInterface(IID_PPV_ARGS(&debug));
            if (validation)
                {
                check(result, "Enable D3D12 Graphics Tools");
                }
            if (SUCCEEDED(result))
                {
                debug -> EnableDebugLayer();
                debug_layer = true;
                if (validation)
                    {
                    debug -> SetEnableGPUBasedValidation(TRUE);
                    enable_device_removed_diagnostics();
                    }
                }
            else
                {
                core::log(core::LogLevel::Warning, "d3d12", "Debug layer unavailable. Install Windows Graphics Tools to enable it.");
                }
            }

        ComPtr <IDXGIFactory6> factory;
        check(CreateDXGIFactory2(0U, IID_PPV_ARGS(&factory)), "Create DXGI factory");
        ComPtr <IDXGIAdapter> warp_adapter;
        if (warp)
            {
            check(factory -> EnumWarpAdapter(IID_PPV_ARGS(&warp_adapter)), "Find WARP adapter");
            }
        check(
              D3D12CreateDevice(warp_adapter . Get(), D3D_FEATURE_LEVEL_11_0, IID_PPV_ARGS(&device_)),
              warp ? "Create WARP device" : "Create D3D12 device"
             );
        HRESULT const adapter_result = warp ?
                                       warp_adapter . As(&adapter_) :
                                       factory -> EnumAdapterByLuid(device_ -> GetAdapterLuid(), IID_PPV_ARGS(&adapter_));
        if (FAILED(adapter_result))
            {
            core::log_format(core::LogLevel::Warning, "d3d12", "Adapter details unavailable (HRESULT 0x{:08X}).",
                             static_cast <unsigned>(adapter_result));
            }
        if (validation)
            {
            check(device_ . As(&info_), "Get D3D12 debug messages");
            }

        static_cast <void>(commands_ . emplace(*device_ . Get()));
        if (window != nullptr)
            {
            static_cast <void>(swap_chain_ . emplace(native(), *factory . Get(), commands_ -> native(), window, color_format));
            }
        core::log_format(
                         core::LogLevel::Info,
                         "d3d12",
                         "{} device ready | {} | debug layer {} | GPU validation {}",
                         warp ? "WARP" : "Hardware",
                         window != nullptr ? "windowed" : "offscreen",
                         debug_layer ? "on" : "off",
                         validation ? "on" : "off"
                        );
        DXGI_ADAPTER_DESC description{};
        if (adapter_ != nullptr && SUCCEEDED(adapter_ -> GetDesc(&description)))
            {
            constexpr unsigned mib = 1024U * 1024U;
            core::log_format(
                             core::LogLevel::Info,
                             "d3d12",
                             "Adapter vendor 0x{:04X}, device 0x{:04X}, {} MiB dedicated video memory",
                             description . VendorId,
                             description . DeviceId,
                             description . DedicatedVideoMemory / mib
                            );
            }
        }

    Device::~Device()
        {
        if (commands_)
            {
            try
                {
                commands_ -> wait_idle();
                }
            catch (...)
                {
                // GPU removal has already invalidated the queued work.
                }
            }
        }

    std::uint64_t Device::timestamp_frequency() const
        {
        return commands_ -> timestamp_frequency();
        }

    std::optional <VideoMemoryBudget> Device::video_memory_budget(DXGI_MEMORY_SEGMENT_GROUP const segment) const
        {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (adapter_ == nullptr || FAILED(adapter_ -> QueryVideoMemoryInfo(0U, segment, &info)))
            {
            return std::nullopt;
            }
        return VideoMemoryBudget{
                .budget_bytes = info . Budget,
                .usage_bytes = info . CurrentUsage,
                .available_for_reservation_bytes = info . AvailableForReservation,
                .reserved_bytes = info . CurrentReservation
                };
        }

    ID3D12GraphicsCommandList & Device::begin() try
        {
        return commands_ -> begin();
        }
    catch (...)
        {
        check_device_removed(native(), "Begin graphics commands");
        throw;
        }

    ID3D12GraphicsCommandList * Device::try_begin_frame() try
        {
        return commands_ -> try_begin();
        }
    catch (...)
        {
        check_device_removed(native(), "Begin graphics commands");
        throw;
        }

    void Device::submit(bool const present_frame, bool const wait)
        {
        if (back_buffer_recording_)
            {
            throw std::logic_error("End back-buffer composition before submitting graphics commands.");
            }
        try
            {
            commands_ -> execute();
            }
        catch (...)
            {
            check_device_removed(native(), "Submit graphics commands");
            throw;
            }
        HRESULT const present_result = present_frame && swap_chain_ ? swap_chain_ -> present(vsync_) : S_OK;
        commands_ -> retire(wait);
        if (FAILED(present_result))
            {
            check_device_removed(native(), "Present window frame");
            check(present_result, "Present window frame");
            }
        validate(wait);
        }

    void Device::wait_idle()
        {
        commands_ -> wait_idle();
        validate(true);
        }

    void Device::enqueue_wait(ID3D12Fence & fence, std::uint64_t const value)
        {
        check(commands_ -> native() . Wait(&fence, value), "Queue graphics dependency");
        }

    void Device::validate(bool const clear)
        {
        if (info_ == nullptr)
            {
            return;
            }
        UINT64 const count = info_ -> GetNumStoredMessages();
        for (UINT64 index = validation_cursor_; index < count; ++index)
            {
            SIZE_T size = 0U;
            check(info_ -> GetMessage(index, nullptr, &size), "Read D3D12 message size");
            std::vector <std::byte> storage(size);
            auto *                  message = reinterpret_cast <D3D12_MESSAGE *>(storage . data());
            check(info_ -> GetMessage(index, message, &size), "Read D3D12 debug message");
            if (message -> Severity <= D3D12_MESSAGE_SEVERITY_WARNING)
                {
                auto const report = std::format("D3D12 validation #{}: {}", static_cast <int>(message -> ID), message -> pDescription);
                auto const level  = message -> Severity == D3D12_MESSAGE_SEVERITY_WARNING ? core::LogLevel::Warning : core::LogLevel::Error;
                core::log(level, "d3d12", report);
                throw std::runtime_error(report);
                }
            }
        validation_cursor_ = count;
        if (clear)
            {
            info_ -> ClearStoredMessages();
            validation_cursor_ = 0U;
            }
        }

    void Device::resize_swap_chain(unsigned const width, unsigned const height) try
        {
        if (swap_chain_ && swap_chain_->needs_resize(width, height))
        {
            if (!commands_ -> all_complete())
                {
                wait_idle();
                }
            swap_chain_ -> resize(width, height);
        }
        }
    catch (...)
        {
        check_device_removed(native(), "Resize swap chain");
        throw;
        }

    bool Device::try_resize_swap_chain(unsigned const width, unsigned const height) try
        {
        if (!swap_chain_ . has_value() || !swap_chain_ -> needs_resize(width, height))
            {
            return true;
            }
        if (!commands_ -> all_complete())
            {
            return false;
            }
        swap_chain_ -> resize(width, height);
        return true;
        }
    catch (...)
        {
        check_device_removed(native(), "Resize swap chain");
        throw;
        }

    HANDLE Device::frame_ready_event() const
        {
        return swap_chain_ ? swap_chain_ -> frame_ready_event() : nullptr;
        }

    D3D12_CPU_DESCRIPTOR_HANDLE Device::begin_back_buffer()
        {
        if (!swap_chain_ . has_value() || back_buffer_recording_)
            {
            throw std::logic_error("A window back buffer is unavailable for composition.");
            }
        transition(
                   recording_list(),
                   swap_chain_ -> back_buffer(),
                   D3D12_RESOURCE_STATE_PRESENT,
                   D3D12_RESOURCE_STATE_RENDER_TARGET
                  );
        back_buffer_recording_ = true;
        return swap_chain_ -> back_buffer_rtv();
        }

    void Device::end_back_buffer()
        {
        if (!back_buffer_recording_)
            {
            throw std::logic_error("No window back buffer is open for composition.");
            }
        transition(
                   recording_list(),
                   swap_chain_ -> back_buffer(),
                   D3D12_RESOURCE_STATE_RENDER_TARGET,
                   D3D12_RESOURCE_STATE_PRESENT
                  );
        back_buffer_recording_ = false;
        }

    void Device::copy_to_back_buffer(ID3D12Resource & image)
        {
        if (!swap_chain_ . has_value())
            {
            return;
            }
        if (back_buffer_recording_)
            {
            throw std::logic_error("Finish back-buffer composition before copying to the window.");
            }
        auto &     list        = recording_list();
        auto &     back_buffer = swap_chain_ -> back_buffer();
        auto const source      = image . GetDesc();
        if (auto const destination = back_buffer . GetDesc();
            source . Width != destination . Width || source . Height != destination . Height || source . Format != destination . Format)
            {
            throw std::invalid_argument("Full-window copying requires a preview matching the swap chain dimensions and format.");
            }
        transition(list, back_buffer, D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
        list . CopyResource(&back_buffer, &image);
        transition(list, back_buffer, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
        }

    ComPtr <ID3D12Resource> Device::upload(std::span <std::byte const> bytes) const
        {
        auto resource = create_buffer(
                                      native(),
                                      bytes . size(),
                                      D3D12_HEAP_TYPE_UPLOAD,
                                      D3D12_RESOURCE_STATE_GENERIC_READ,
                                      L"CPU staging"
                                     );
        constexpr D3D12_RANGE no_read{.Begin = 0U, .End = 0U};
        void *            mapped = nullptr;
        check(resource -> Map(0U, &no_read, &mapped), "Map upload buffer");
        static_cast <void>(std::ranges::copy(bytes, static_cast <std::byte *>(mapped)));
        D3D12_RANGE const written{.Begin = 0U, .End = bytes . size()};
        resource -> Unmap(0U, &written);
        return resource;
        }

    ComPtr <ID3D12Resource> Device::stage_upload(std::uint64_t const bytes)
        {
        if (bytes == 0U)
            {
            throw std::invalid_argument("An upload submission requires a nonempty staging arena.");
            }
        commands_ -> prepare_slot();
        constexpr std::uint64_t max_pooled_bytes = 16U * 1024U * 1024U;
        auto &                  pooled           = staging_[command_slot()];
        ComPtr <ID3D12Resource> resource;
        if (bytes > max_pooled_bytes)
            {
            resource = create_buffer(
                                     native(),
                                     bytes,
                                     D3D12_HEAP_TYPE_UPLOAD,
                                     D3D12_RESOURCE_STATE_GENERIC_READ,
                                     L"Large upload staging"
                                    );
            ++staging_stats_ . transient_allocations;
            }
        else
            {
            if (auto const old_capacity = pooled != nullptr ? pooled -> GetDesc() . Width : 0U; bytes > old_capacity)
                {
                auto const capacity = std::bit_ceil(std::max <std::uint64_t>(bytes, 64U * 1024U));
                pooled              = create_buffer(
                                                    native(),
                                                    capacity,
                                                    D3D12_HEAP_TYPE_UPLOAD,
                                                    D3D12_RESOURCE_STATE_GENERIC_READ,
                                                    L"Reusable upload staging"
                                                   );
                staging_stats_ . reusable_capacity_bytes += capacity - old_capacity;
                ++staging_stats_ . reusable_allocations;
                }
            else
                {
                ++staging_stats_ . reuses;
                }
            resource = pooled;
            }
        staging_stats_ . staged_bytes += bytes;
        return resource;
        }

    void Device::retain_upload_targets(std::span <ID3D12Resource *const> const resources)
        {
        commands_ -> keep_alive(resources);
        }

    void Device::defer_release(std::span <ID3D12Resource *const> const resources)
        {
        commands_ -> defer_release(resources);
        }

    UploadStagingStats Device::upload_staging_stats() const
        {
        auto stats                 = staging_stats_;
        stats . deferred_resources = commands_ -> retired_resource_count();
        return stats;
        }

    std::vector <std::uint8_t> Device::read_rgba(ID3D12Resource & image, D3D12_RESOURCE_STATES const current_state)
        {
        if (image . GetDesc() . Format != color_format)
            {
            throw std::invalid_argument("Preview readback requires an RGBA8 UNORM texture.");
            }
        return read_texture_2d(image, current_state);
        }

    std::vector <std::uint8_t> Device::read_texture_2d(ID3D12Resource & image, D3D12_RESOURCE_STATES const current_state)
        {
        auto const desc = image . GetDesc();
        if (desc . Dimension != D3D12_RESOURCE_DIMENSION_TEXTURE2D || static_cast <UINT>(desc . DepthOrArraySize) != 1U ||
            desc . SampleDesc . Count != 1U)
            {
            throw std::invalid_argument("Readback requires a non-array 2D texture with one sample per pixel.");
            }
        bool const block_compressed = (desc . Format >= DXGI_FORMAT_BC1_TYPELESS && desc . Format <= DXGI_FORMAT_BC5_SNORM) ||
                                      (desc . Format >= DXGI_FORMAT_BC6H_TYPELESS && desc . Format <= DXGI_FORMAT_BC7_UNORM_SRGB);
        if (block_compressed)
            {
            throw std::invalid_argument("Readback requires an uncompressed 2D texture.");
            }
        D3D12_FEATURE_DATA_FORMAT_INFO format_info{.Format = desc . Format, .PlaneCount = 0U};
        check(
              device_ -> CheckFeatureSupport(D3D12_FEATURE_FORMAT_INFO, &format_info, d3d_uint <sizeof(format_info)>()),
              "Read texture format plane count"
             );
        if (static_cast <UINT>(format_info . PlaneCount) != 1U)
            {
            throw std::invalid_argument("Readback requires a single-plane 2D texture.");
            }
        D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
        UINT64                             bytes = 0U;
        UINT64                             row_size = 0U;
        unsigned                           rows  = 0U;
        device_ -> GetCopyableFootprints(&desc, 0U, 1U, 0U, &footprint, &rows, &row_size, &bytes);
        if (rows != desc . Height || row_size == 0U || bytes == UINT64_MAX)
            {
            throw std::invalid_argument("Readback requires an uncompressed 2D texture.");
            }
        auto const readback = create_buffer(
                                      native(),
                                      bytes,
                                      D3D12_HEAP_TYPE_READBACK,
                                      D3D12_RESOURCE_STATE_COPY_DEST,
                                      L"Texture readback"
                                     );
        auto &     list              = begin();
        bool const transition_needed = (current_state & D3D12_RESOURCE_STATE_COPY_SOURCE) == 0;
        if (transition_needed)
            {
            transition(list, image, current_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            }
        D3D12_TEXTURE_COPY_LOCATION const source{
                .pResource = &image,
                .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
                .SubresourceIndex = 0U
                };
        D3D12_TEXTURE_COPY_LOCATION const target{
                .pResource = readback . Get(),
                .Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
                .PlacedFootprint = footprint
                };
        list . CopyTextureRegion(&target, 0U, 0U, 0U, &source, nullptr);
        if (transition_needed)
            {
            transition(list, image, D3D12_RESOURCE_STATE_COPY_SOURCE, current_state);
            }
        submit();

        std::size_t const          row_bytes = row_size;
        std::vector <std::uint8_t> pixels(row_bytes * desc . Height);
        void *                     mapped = nullptr;
        D3D12_RANGE const          range{.Begin = 0U, .End = bytes};
        check(readback -> Map(0U, &range, &mapped), "Map frame readback");
        auto const * source_bytes = static_cast <std::uint8_t const *>(mapped) + footprint . Offset;
        for (unsigned row = 0U; row < desc . Height; ++row)
            {
            auto const * source_row = source_bytes + static_cast <std::size_t>(footprint . Footprint . RowPitch) * row;
            static_cast <void>(std::ranges::copy(std::span(source_row, row_bytes), pixels . data() + row_bytes * row));
            }
        constexpr D3D12_RANGE no_write{.Begin = 0U, .End = 0U};
        readback -> Unmap(0U, &no_write);
        return pixels;
        }

    void Device::transition(
            ID3D12GraphicsCommandList & list,
            ID3D12Resource &            resource,
            D3D12_RESOURCE_STATES const before,
            D3D12_RESOURCE_STATES const after
            )
        {
        D3D12_RESOURCE_BARRIER const barrier{
                .Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
                .Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE,
                .Transition = {.pResource = &resource, .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, .StateBefore = before, .StateAfter = after}
                };
        list . ResourceBarrier(1U, &barrier);
        }
    } // namespace tajs::graphics
