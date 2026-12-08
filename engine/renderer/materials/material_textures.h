#pragma once

#include "engine/renderer/geometry/render_resources.h"
#include "engine/renderer/geometry/scene.h"

#include <unordered_map>

namespace tajs::graphics {
class DescriptorHeap;
}

namespace tajs::renderer {
class MaterialTextures {
public:
    // Tier 1 permits 128 SRVs per shader stage: 32 fixed inputs plus 96 material maps.
    static constexpr unsigned tier1_capacity = 96;
    static constexpr unsigned extended_capacity = 16'384;
    static unsigned capacity_for(graphics::Device& device);

    struct Publication {
        using Slots = std::unordered_map<RenderTextureKey, unsigned, RenderTextureKeyHash>;
        std::vector<std::shared_ptr<RenderTexture const>> entries;
        Slots                                             slots;
        unsigned                                          uploads = 0;

        [[nodiscard]] std::uint32_t binding(assets::TextureBinding const& binding, assets::TextureColorSpace color_space) const;
    };

    MaterialTextures(RenderResources& resources, graphics::DescriptorHeap const& heap, unsigned first_slot, unsigned capacity);
    static void validate_bindings(std::span<SceneInstance const> instances);
    Publication prepare(std::span<SceneInstance const> instances);
    void retiring_resources(Publication const& publication, std::vector<ID3D12Resource*>& resources) const;
    void publish(Publication publication);

private:
    void write_descriptor(unsigned index, RenderTexture const* entry) const;

    RenderResources&                resources_;
    graphics::Device&               device_;
    graphics::DescriptorHeap const& heap_;
    unsigned const                  first_slot_;
    unsigned const                  capacity_;
    Publication                     current_;
};
} // namespace tajs::renderer
