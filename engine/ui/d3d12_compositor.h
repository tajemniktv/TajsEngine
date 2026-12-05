#pragma once

#include <d3d12.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>

namespace tajs::graphics
    {
    class Device;
    }

namespace tajs::ui
    {
    class DrawList;

    struct ImageBinding
        {
        std::uint64_t    id;
        ID3D12Resource * resource;
        DXGI_FORMAT      format;
        };

    struct CompositionStats
        {
        std::uint64_t frames      = 0;
        std::uint64_t gpu_samples = 0;
        std::size_t   atlas_pages = 0;
        std::size_t   glyphs      = 0;
        std::size_t   batches     = 0;
        double        cpu_ms      = 0;
        double        gpu_ms      = 0;
        };

    // Records onto the application's open direct list. Sources must be shader-readable.
    // Per-submission descriptors and image references remain valid until that slot retires.
    class D3D12Compositor
        {
        public:
            D3D12Compositor(graphics::Device & device, const std::filesystem::path & shaders);
            ~D3D12Compositor();
            D3D12Compositor(const D3D12Compositor &)             = delete;
            D3D12Compositor & operator=(const D3D12Compositor &) = delete;

            void record(
                    ID3D12GraphicsCommandList &    commands,
                    D3D12_CPU_DESCRIPTOR_HANDLE    destination,
                    unsigned                       width,
                    unsigned                       height,
                    float                          dpi_scale,
                    const DrawList &               draw_list,
                    std::span <const ImageBinding> images
                    );
            void             enable_profiling();
            CompositionStats stats() const;

        private:
            struct Impl;
            std::unique_ptr <Impl> impl_;
        };
    } // namespace tajs::ui
