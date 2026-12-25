#pragma once

#include <d3d12.h>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>

namespace tajs::graphics {
class Device;
}

namespace tajs::ui {
class DrawList;

struct ImageBinding {
    std::uint64_t   id;
    ID3D12Resource* resource;
    DXGI_FORMAT     format;
    bool            premultiplied = false;
};

enum class CompositionLayer { Complete, Scene, Overlay };

struct CompositionOptions {
    CompositionLayer layer = CompositionLayer::Complete;
    // Scene draws just this image. Overlay erases its clipped/rounded coverage
    // at the original painter-order position, then adds its premultiplied overlay.
    // The resulting transparent target contains premultiplied display RGB.
    std::uint64_t scene_texture = 0;
    std::uint64_t diagnostic_id = 0;
    std::uint64_t host_id = 0;
};

struct CompositionStats {
    std::uint64_t frames = 0;
    std::uint64_t gpu_samples = 0;
    std::uint64_t atlas_evictions = 0;
    std::size_t   atlas_pages = 0;
    std::size_t   active_faces = 0;
    std::size_t   glyphs = 0;
    std::size_t   batches = 0;
    double        cpu_ms = 0;
    double        gpu_ms = 0;
};

// Records onto the application's open direct list. Sources must be shader-readable.
// Per-submission descriptors and image references remain valid until that slot retires.
class D3D12Compositor {
public:
    D3D12Compositor(graphics::Device& device, std::filesystem::path const& shaders);
    ~D3D12Compositor();
    D3D12Compositor(D3D12Compositor const&) = delete;
    D3D12Compositor& operator=(D3D12Compositor const&) = delete;

    void record(ID3D12GraphicsCommandList& commands, D3D12_CPU_DESCRIPTOR_HANDLE destination, unsigned width, unsigned height,
                float dpi_scale, DrawList const& draw_list, std::span<ImageBinding const> images, CompositionOptions options = {});
    void set_atlas_page_budget(std::size_t max_pages);
    void enable_profiling();
    [[nodiscard]] CompositionStats stats() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace tajs::ui
