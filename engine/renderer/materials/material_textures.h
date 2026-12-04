#pragma once

#include "engine/graphics/memory/texture_upload.h"
#include "engine/renderer/geometry/scene.h"

namespace tajs::graphics {
class DescriptorHeap;
}

namespace tajs::renderer {

class MaterialTextures {
public:
    // Keep the frame SRVs and these bindings within the Tier 1 pixel-shader limit.
    static constexpr unsigned capacity = 112;

    struct Entry {
        std::shared_ptr<const assets::ImageAsset> image;
        graphics::TextureColorSpace color_space{};
        graphics::SampledTexture texture;
    };

    struct Publication {
        std::array<Entry, capacity> entries{};
        unsigned uploads = 0;

        std::uint32_t binding(const assets::TextureBinding &binding, graphics::TextureColorSpace color_space) const;
    };

    MaterialTextures(graphics::Device &device, const graphics::DescriptorHeap &heap, unsigned first_slot);
    Publication prepare(std::span<const SceneInstance> instances);
    void publish(Publication publication);

private:
    void write_descriptor(unsigned index, const Entry &entry) const;

    graphics::Device &device_;
    const graphics::DescriptorHeap &heap_;
    const unsigned first_slot_;
    Publication current_;
};

} // namespace tajs::renderer
