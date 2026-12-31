#pragma once

#include "engine/renderer/geometry/render_resources.h"
#include "engine/renderer/geometry/scene.h"
#include "engine/renderer/materials/material_mip_stats.h"
#include "engine/scene/render_settings.h"

#include <map>
#include <optional>
#include <stdexcept>
#include <unordered_map>

namespace tajs::graphics {
class DescriptorHeap;
}

namespace tajs::renderer {
struct MaterialMipReader;

enum class MaterialTextureAllocationStage { Destination, Staging };

class MaterialTextureAllocationError final : public std::runtime_error {
public:
    MaterialTextureAllocationError(MaterialTextureAllocationStage stage, char const* detail);
    [[nodiscard]] MaterialTextureAllocationStage stage() const noexcept { return stage_; }

private:
    MaterialTextureAllocationStage stage_;
};

struct RenderMaterialBindingKey {
    RenderTextureKey         texture;
    unsigned                 texcoord = 0;
    unsigned                 sampler = 0;
    assets::TextureTransform transform{};
    assets::TextureSampling  sampling{};

    bool operator==(RenderMaterialBindingKey const&) const = default;
};

struct RenderMaterialBindingKeyHash {
    std::size_t operator()(RenderMaterialBindingKey const& key) const noexcept;
};

struct GpuTextureBinding {
    std::uint32_t     texture = 0; // Relative to the material texture descriptor range.
    std::uint32_t     sampler = 0;
    std::uint32_t     flags = 0;     // UV1, BC5 XY normal, transform changes tangent frame.
    std::uint32_t     filtering = 0; // Nearest mag/min bits 0/1, mip mode in bits 2..3.
    DirectX::XMFLOAT3 uv_row0{1, 0, 0};
    DirectX::XMFLOAT3 uv_row1{0, 1, 0};
    std::uint32_t     product_extent = 0; // Cooked level zero, independent of the bound suffix.

    void set_product_extent(unsigned width, unsigned height) {
        static_assert(D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION <= UINT16_MAX);
        product_extent = width | (height << 16U);
    }
};

static_assert(sizeof(GpuTextureBinding) == 44U);
static_assert(offsetof(GpuTextureBinding, product_extent) == 40U);
static_assert(offsetof(GpuTextureBinding, filtering) == 12U);
static_assert(offsetof(GpuTextureBinding, uv_row0) == 16U);
static_assert(offsetof(GpuTextureBinding, uv_row1) == 28U);

class MaterialTextures {
public:
    static constexpr unsigned slot_count = 16'384;

    struct Publication {
        struct StreamView {
            std::shared_ptr<MaterialMipStream> stream;
            std::shared_ptr<MaterialMipReader> demand;
        };
        struct Footprint {
            unsigned             instance;
            unsigned             slot;
            unsigned             binding;
            std::array<float, 2> scale;
        };
        bool                           streaming = false;
        std::map<unsigned, StreamView> streams;
        std::vector<Footprint>         footprints;
        MaterialMipStats               traffic;
        struct Slot {
            unsigned       index = 0;
            MaterialMipPin pin = MaterialMipPin::None;
        };
        using Slots = std::unordered_map<RenderTextureKey, Slot, RenderTextureKeyHash>;
        std::vector<std::shared_ptr<RenderTexture const>> entries;
        Slots                                             slots;
        struct BindingTable {
            std::unordered_map<RenderMaterialBindingKey, std::uint32_t, RenderMaterialBindingKeyHash> indices;
            std::vector<GpuTextureBinding>                                                            records;
        };
        std::shared_ptr<BindingTable const>    bindings;
        Microsoft::WRL::ComPtr<ID3D12Resource> binding_buffer;
        unsigned                               uploads = 0;

        [[nodiscard]] std::uint32_t binding(assets::TextureBinding const& binding, assets::TextureColorSpace color_space) const;
    };

    MaterialTextures(RenderResources& resources, graphics::DescriptorHeap const& heap, unsigned first_slot);
    [[nodiscard]] Publication const& current() const { return current_; }
    static bool same_bindings(assets::SurfaceMaterial const& a, assets::SurfaceMaterial const& b);
    static void validate_bindings(std::span<SceneInstance const> instances);
    Publication prepare(std::span<SceneInstance const> instances, unsigned stream_cpu_mib = 0);
    bool update_mips(std::span<SceneInstance const> instances, RenderMeshMap const& meshes, scene::Camera const& camera, unsigned width,
                     unsigned height, unsigned budget_kib, unsigned gpu_mib = 2048, unsigned cpu_mib = 512, bool yield_detail = false);
    // Keep the bound suffix, relinquish finer requests until the next prepare.
    void withdraw_mip_demand();
    struct TextureFootprint {
        // Product mip indices for this view. Admission may include pending
        // work. Resident is the bound suffix base, independent of sampling.
        struct Stream {
            unsigned requested, admitted, resident;
        };
        // first_mip is the resource offset. A separate coarse allocation
        // starts at zero even when its first product level is much coarser.
        unsigned              slot, width, height, format, levels, first_mip, mapped_tiles;
        std::size_t           encoded_bytes, payload_bytes, fallback_bytes;
        std::optional<Stream> stream{}; // Absent for pinned products.
        MaterialMipPin        pin = MaterialMipPin::None;
    };
    [[nodiscard]] std::vector<TextureFootprint> footprints() const;
    [[nodiscard]] MaterialMipStats const& mip_stats() const { return mip_stats_; }
    // Another view may already own the new texture at the same slot index.
    [[nodiscard]] bool changed(Publication const& next) const {
        return current_.binding_buffer != next.binding_buffer || current_.entries != next.entries;
    }
    void retiring_resources(Publication const& publication, std::vector<ID3D12Resource*>& resources) const;
    void publish(Publication publication);

private:
    void release_mip_demand(Publication const* replacement);
    void write_descriptor(unsigned index, RenderTexture const* entry) const;

    RenderResources&                resources_;
    graphics::Device&               device_;
    graphics::DescriptorHeap const& heap_;
    unsigned const                  first_slot_;
    Publication                     current_;
    MaterialMipStats                mip_stats_;
    bool                            gpu_trimming_ = false;
    unsigned                        next_slot_ = 1U;
};
} // namespace tajs::renderer
