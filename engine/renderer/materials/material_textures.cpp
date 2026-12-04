#include "engine/renderer/materials/material_textures.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/descriptors/descriptor_heap.h"

#include <algorithm>
#include <stdexcept>

namespace tajs::renderer {
namespace {
using graphics::TextureColorSpace;

struct Request {
    std::shared_ptr<const assets::ImageAsset> image;
    TextureColorSpace color_space;

    bool operator==(const Request &) const = default;
};

Request request(const MaterialTextures::Entry &entry) {
    return {entry.image, entry.color_space};
}
} // namespace

std::uint32_t MaterialTextures::Publication::binding(const assets::TextureBinding &binding,
                                                      TextureColorSpace color_space) const {
    if (!binding.image) {
        return 0;
    }
    const auto slot = std::ranges::find(entries, Request{binding.image, color_space}, request);
    if (slot == entries.end()) {
        throw std::logic_error("A material references a texture outside the publication.");
    }
    const auto index = static_cast<std::uint32_t>(slot - entries.begin());
    const auto sampler = 3U * static_cast<unsigned>(binding.address_u) + static_cast<unsigned>(binding.address_v);
    return index | (binding.texcoord << 8U) | (sampler << 9U);
}

MaterialTextures::MaterialTextures(graphics::Device &device, const graphics::DescriptorHeap &heap, unsigned first_slot)
    : device_(device), heap_(heap), first_slot_(first_slot) {
    // Populate unused entries with valid null SRVs for devices that validate the entire table.
    for (unsigned index = 0; index < capacity; ++index) {
        write_descriptor(index, current_.entries[index]);
    }
}

MaterialTextures::Publication MaterialTextures::prepare(std::span<const SceneInstance> instances) {
    std::vector<Request> requests;
    const auto add = [&](const assets::TextureBinding &binding, TextureColorSpace color_space) {
        const Request key{binding.image, color_space};
        if (binding.image && std::ranges::find(requests, key) == requests.end()) {
            if (requests.size() == capacity - 1) {
                throw std::length_error("This scene exceeds the renderer's 111 material texture view limit.");
            }
            requests.push_back(key);
        }
    };
    for (const auto &instance : instances) {
        const auto &m = instance.material;
        add(m.base_color_texture, TextureColorSpace::Srgb);
        add(m.metallic_roughness_texture, TextureColorSpace::Linear);
        add(m.normal_texture, TextureColorSpace::Linear);
        add(m.occlusion_texture, TextureColorSpace::Linear);
        add(m.emissive_texture, TextureColorSpace::Srgb);
    }

    Publication publication;
    for (std::size_t index = 1; index < capacity; ++index) {
        const auto &old = current_.entries[index];
        if (old.image && std::ranges::find(requests, request(old)) != requests.end()) {
            publication.entries[index] = old;
        }
    }

    std::vector<platform::RgbaImage> decoded;
    std::vector<unsigned> new_slots;
    unsigned free_slot = 1;
    for (const auto &needed : requests) {
        if (std::ranges::find(publication.entries, needed, request) != publication.entries.end()) {
            continue;
        }
        while (publication.entries[free_slot].image) {
            ++free_slot;
        }
        publication.entries[free_slot] = {needed.image, needed.color_space, {}};
        decoded.push_back(platform::decode_texture_image(needed.image->encoded));
        new_slots.push_back(free_slot++);
    }

    std::vector<graphics::SampledTextureUpload> uploads;
    uploads.reserve(new_slots.size());
    for (std::size_t index = 0; index < new_slots.size(); ++index) {
        uploads.push_back({decoded[index], publication.entries[new_slots[index]].color_space, L"Scene material texture"});
    }
    if (!uploads.empty()) {
        auto textures = graphics::upload_sampled_textures(device_, uploads);
        for (std::size_t index = 0; index < new_slots.size(); ++index) {
            publication.entries[new_slots[index]].texture = std::move(textures[index]);
        }
    }
    publication.uploads = static_cast<unsigned>(new_slots.size());
    return publication;
}

void MaterialTextures::write_descriptor(unsigned index, const Entry &entry) const {
    const auto slot = heap_.cpu(first_slot_ + index);
    if (entry.texture.resource) {
        entry.texture.write_srv(device_.native(), slot);
        return;
    }
    D3D12_SHADER_RESOURCE_VIEW_DESC view{
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING
    };
    view.Texture2D.MipLevels = 1;
    device_.native().CreateShaderResourceView(nullptr, &view, slot);
}

void MaterialTextures::publish(Publication publication) {
    // The direct queue retires every frame before a scene is mutated.
    for (unsigned index = 1; index < capacity; ++index) {
        const auto &entry = publication.entries[index];
        if (entry.texture.resource.Get() != current_.entries[index].texture.resource.Get()) {
            write_descriptor(index, entry);
        }
    }
    current_ = std::move(publication);
}

} // namespace tajs::renderer
