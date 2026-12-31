#include "engine/renderer/materials/material_textures.h"
#include "engine/renderer/materials/material_mips.h"
#include "engine/renderer/materials/texture_product_upload.h"

#include "engine/assets/texture_product.h"
#include "engine/core/tasks.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/resources/resource.h"
#include "engine/platform/hdr_image.h"
#include "engine/renderer/frame/frame_layout.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <format>
#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::renderer {
namespace {
using assets::TextureColorSpace;

DXGI_FORMAT shader_format(assets::TextureProductSettings const settings) {
    using enum assets::TextureCompression;
    if (settings.color_space != assets::TextureColorSpace::Linear && settings.color_space != assets::TextureColorSpace::SRgb) {
        throw std::invalid_argument("Texture products require an effective linear or sRGB color space.");
    }
    bool const srgb = settings.color_space == assets::TextureColorSpace::SRgb;
    switch (settings.compression) {
        case None:
            return srgb ? DXGI_FORMAT_R8G8B8A8_UNORM_SRGB : DXGI_FORMAT_R8G8B8A8_UNORM;
        case BC1:
            return srgb ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;
        case BC3:
            return srgb ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;
        case BC4:
            if (srgb)
                throw std::invalid_argument("BC4 requires linear data.");
            return DXGI_FORMAT_BC4_UNORM;
        case BC5MetallicRoughness:
        case BC5:
            if (srgb) {
                throw std::invalid_argument("BC5 requires linear two-channel data.");
            }
            return DXGI_FORMAT_BC5_UNORM;
        case BC7:
            return srgb ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
    }
    throw std::invalid_argument("Unknown texture compression format.");
}

struct MaterialBinding {
    constexpr MaterialBinding(assets::TextureBinding assets::SurfaceMaterial::* binding, TextureColorSpace const fallback,
                              bool const is_normal = false)
        : member(binding), color_space(fallback), normal(is_normal) {}

    assets::TextureBinding assets::SurfaceMaterial::* member;
    TextureColorSpace                                 color_space;
    bool                                              normal;
};

constexpr std::array<MaterialBinding, 25U> material_bindings{
    {{&assets::SurfaceMaterial::base_color_texture, TextureColorSpace::SRgb},
     {&assets::SurfaceMaterial::metallic_roughness_texture, TextureColorSpace::Linear},
     {&assets::SurfaceMaterial::metallic_texture, TextureColorSpace::Linear},
     {&assets::SurfaceMaterial::normal_texture, TextureColorSpace::Linear, true},
     {&assets::SurfaceMaterial::occlusion_texture, TextureColorSpace::Linear},
     {&assets::SurfaceMaterial::emissive_texture, TextureColorSpace::SRgb},
     {&assets::SurfaceMaterial::specular_texture, TextureColorSpace::Linear},
     {&assets::SurfaceMaterial::specular_color_texture, TextureColorSpace::SRgb},
     {&assets::SurfaceMaterial::coat_texture, TextureColorSpace::Linear},
     {&assets::SurfaceMaterial::coat_roughness_texture, TextureColorSpace::Linear},
     {&assets::SurfaceMaterial::coat_normal_texture, TextureColorSpace::Linear, true},
     {&assets::SurfaceMaterial::sheen_color_texture, TextureColorSpace::SRgb},
     {&assets::SurfaceMaterial::sheen_roughness_texture, TextureColorSpace::Linear},
     {&assets::SurfaceMaterial::transmission_texture, TextureColorSpace::Linear},
     {&assets::SurfaceMaterial::thickness_texture, TextureColorSpace::Linear},
     {&assets::SurfaceMaterial::diffuse_transmission_texture, TextureColorSpace::Linear},
     {&assets::SurfaceMaterial::diffuse_transmission_color_texture, TextureColorSpace::SRgb},
     {&assets::SurfaceMaterial::iridescence_texture, TextureColorSpace::Linear},
     {&assets::SurfaceMaterial::iridescence_thickness_texture, TextureColorSpace::Linear},
     {&assets::SurfaceMaterial::anisotropy_texture, TextureColorSpace::Linear},
     {&assets::SurfaceMaterial::specular_glossiness_texture, TextureColorSpace::SRgb},
     {&assets::SurfaceMaterial::retroreflection_texture, TextureColorSpace::Linear},
     {&assets::SurfaceMaterial::scatter_texture, TextureColorSpace::Linear},
     {&assets::SurfaceMaterial::multiscatter_color_texture, TextureColorSpace::SRgb},
     {&assets::SurfaceMaterial::bump_texture, TextureColorSpace::Linear}}};

template <typename Visit> void visit_material_bindings(assets::SurfaceMaterial const& material, Visit const& visit) {
    for (auto const& slot : material_bindings) {
        auto const& binding = material.*slot.member;
        if (binding.image) {
            visit(binding, slot.color_space, slot.normal);
        }
    }
    if (material.paint_modifiers.image)
        visit(material.paint_modifiers, TextureColorSpace::Linear, false);
    for (auto const* layer_ptr : {&material.masked_layer, &material.masked_layer2}) {
        auto const& layer = *layer_ptr;
        if (!layer)
            continue;
        for (auto const& [binding, space] :
             {std::pair{&layer->mask, TextureColorSpace::Linear}, std::pair{&layer->color_map, TextureColorSpace::SRgb},
              std::pair{&layer->metallic_map, TextureColorSpace::Linear},
              std::pair{&layer->metallic_roughness_map, TextureColorSpace::Linear}}) {
            if (binding->image) {
                visit(*binding, space, false);
            }
        }
        if (layer->normal_map.image) {
            visit(layer->normal_map, TextureColorSpace::Linear, true);
        }
    }
}

void validate_sampler(assets::TextureBinding const& binding) {
    using assets::TextureAddress;
    if (binding.texcoord > 1U) {
        throw std::invalid_argument("A material texture binding requires texture coordinate set 0 or 1.");
    }
    if (binding.address_u < TextureAddress::Repeat || binding.address_u > TextureAddress::Mirror ||
        binding.address_v < TextureAddress::Repeat || binding.address_v > TextureAddress::Mirror ||
        !assets::valid_texture_sampling(binding.sampling)) {
        throw std::invalid_argument("A material texture binding has an invalid address mode.");
    }
    if (!std::ranges::all_of(binding.transform.offset, [](float value) { return std::isfinite(value); }) ||
        !std::ranges::all_of(binding.transform.scale, [](float value) { return std::isfinite(value); }) ||
        !std::isfinite(binding.transform.rotation)) {
        throw std::invalid_argument("A material texture transform must be finite.");
    }
}

struct Request {
    std::shared_ptr<assets::ImageAsset const> image;
    RenderTextureKey                          key;
};

RenderTextureKey texture_key(assets::TextureBinding const& binding, TextureColorSpace const fallback) {
    if (binding.image && platform::is_hdr_image(binding.image->bytes())) {
        if (binding.compression != assets::TextureCompression::None) {
            throw std::invalid_argument("HDR material textures use uncompressed float storage; choose None for compression.");
        }
        return {.image = binding.image.get(),
                .color_space = TextureColorSpace::Linear,
                .compression = binding.compression,
                .mipmaps = binding.generate_mips,
                .max_dimension = binding.max_dimension};
    }
    auto const space = binding.color_space == assets::TextureColorSpace::Automatic ? fallback
                       : binding.color_space == assets::TextureColorSpace::SRgb    ? TextureColorSpace::SRgb
                                                                                   : TextureColorSpace::Linear;
    return {.image = binding.image.get(),
            .color_space = space,
            .compression = binding.compression,
            .mipmaps = binding.generate_mips,
            .max_dimension = binding.max_dimension};
}

MaterialMipPin mip_pin(assets::SurfaceMaterial const& material, assets::TextureBinding const& binding, RenderTextureKey const& key) {
    bool const color = &binding == &material.base_color_texture;
    if (color && (!(material.alpha_cutoff <= 0.F) || material.alpha_blend)) {
        return MaterialMipPin::Coverage;
    }
    if (!key.mipmaps) {
        return MaterialMipPin::NoMipmaps;
    }
    if (binding.sampling.mipmaps == assets::TextureMipFilter::None) {
        return MaterialMipPin::BaseSampler;
    }
    if (platform::is_hdr_image(binding.image->bytes())) {
        return MaterialMipPin::Hdr;
    }
    if (color) {
        return key.color_space == TextureColorSpace::SRgb ? MaterialMipPin::None : MaterialMipPin::LinearColor;
    }
    if (&binding == &material.normal_texture || &binding == &material.metallic_roughness_texture ||
        &binding == &material.metallic_texture || &binding == &material.occlusion_texture) {
        return key.color_space == TextureColorSpace::Linear ? MaterialMipPin::None : MaterialMipPin::SrgbData;
    }
    return MaterialMipPin::Binding;
}

RenderMaterialBindingKey binding_key(assets::TextureBinding const& binding, TextureColorSpace const fallback) {
    return {.texture = texture_key(binding, fallback),
            .texcoord = binding.texcoord,
            .sampler = 3U * static_cast<unsigned>(binding.address_u) + static_cast<unsigned>(binding.address_v),
            .transform = binding.transform,
            .sampling = binding.sampling};
}
} // namespace

MaterialTextureAllocationError::MaterialTextureAllocationError(MaterialTextureAllocationStage stage, char const* detail)
    : std::runtime_error(std::format("Material texture {} allocation failed. {}",
                                     stage == MaterialTextureAllocationStage::Destination ? "destination" : "upload staging", detail)),
      stage_(stage) {}

std::size_t RenderMaterialBindingKeyHash::operator()(RenderMaterialBindingKey const& key) const noexcept {
    auto       result = RenderTextureKeyHash{}(key.texture);
    auto const combine = [&](std::size_t value) { result ^= value + 0x9e3779b9U + (result << 6U) + (result >> 2U); };
    combine(std::hash<unsigned>{}(key.texcoord));
    combine(std::hash<unsigned>{}(key.sampler));
    for (float value : key.transform.offset) {
        combine(std::hash<float>{}(value));
    }
    for (float value : key.transform.scale) {
        combine(std::hash<float>{}(value));
    }
    combine(std::hash<float>{}(key.transform.rotation));
    combine(std::hash<unsigned>{}(static_cast<unsigned>(key.sampling.minification)));
    combine(std::hash<unsigned>{}(static_cast<unsigned>(key.sampling.magnification)));
    combine(std::hash<unsigned>{}(static_cast<unsigned>(key.sampling.mipmaps)));
    return result;
}

graphics::SampledTextureUpload texture_product_upload(assets::TextureProduct const& product, wchar_t const* name,
                                                      graphics::MemorySubsystem const subsystem) {
    return {.format = product.float_pixels ? DXGI_FORMAT_R32G32B32A32_FLOAT : shader_format(product.settings),
            .mips = product.mips,
            .bytes = product.bytes,
            .name = name,
            .subsystem = subsystem};
}

std::uint32_t MaterialTextures::Publication::binding(assets::TextureBinding const& binding, TextureColorSpace const color_space) const {
    if (binding.image == nullptr) {
        return 0U;
    }
    validate_sampler(binding);
    auto const found = bindings->indices.find(binding_key(binding, color_space));
    if (found == bindings->indices.end()) {
        throw std::logic_error("A material references a texture outside the publication.");
    }
    return found->second;
}

MaterialTextures::MaterialTextures(RenderResources& resources, graphics::DescriptorHeap const& heap, unsigned const first_slot)
    : resources_(resources), device_(resources.device()), heap_(heap), first_slot_(first_slot) {
    write_descriptor(0U, {});
    frame_layout::structured_view(device_.native(), nullptr, 1U, sizeof(GpuTextureBinding), heap_.cpu(frame_layout::material_bindings_srv));
}

bool MaterialTextures::same_bindings(assets::SurfaceMaterial const& a, assets::SurfaceMaterial const& b) {
    // Alpha coverage pins base color mips. Layered materials take the general path.
    return !a.masked_layer && !a.masked_layer2 && !b.masked_layer && !b.masked_layer2 && a.alpha_blend == b.alpha_blend &&
           a.alpha_cutoff == b.alpha_cutoff && a.paint_modifiers == b.paint_modifiers &&
           std::ranges::all_of(material_bindings, [&](auto const& slot) { return a.*slot.member == b.*slot.member; });
}

void MaterialTextures::validate_bindings(std::span<SceneInstance const> const instances) {
    for (auto const& instance : instances) {
        visit_material_bindings(instance.material, [](auto const& binding, auto, bool) { validate_sampler(binding); });
        auto const& metallic = instance.material.metallic_texture;
        if (metallic.image && (metallic.color_space == TextureColorSpace::SRgb || metallic.compression == assets::TextureCompression::BC5))
            throw std::invalid_argument("The independent metallic map requires a linear blue channel.");
        for (auto const* layer_ptr : {&instance.material.masked_layer, &instance.material.masked_layer2}) {
            auto const& layer = *layer_ptr;
            if (!layer)
                continue;
            auto const unit = [](float value) { return value >= 0.F && value <= 1.F; };
            if (!layer->mask.image || !unit(layer->roughness) || !unit(layer->metallic) || !std::isfinite(layer->normal_scale) ||
                !unit(layer->color.x) || !unit(layer->color.y) || !unit(layer->color.z) || instance.material.specular_glossiness ||
                instance.material.alpha_blend || instance.material.alpha_cutoff > 0.F) {
                throw std::invalid_argument(
                    "A masked overlay needs a mask and unit-range color and factors on an opaque metallic-roughness surface.");
            }
            if (layer->metallic_map.image && layer->metallic_map.compression == assets::TextureCompression::BC5)
                throw std::invalid_argument("The independent metallic map requires a blue channel.");
            for (auto const* binding : {&layer->mask, &layer->metallic_roughness_map, &layer->metallic_map, &layer->normal_map}) {
                if (binding->image && binding->color_space == TextureColorSpace::SRgb) {
                    throw std::invalid_argument("A masked overlay requires linear mask, metallic-roughness, and normal maps.");
                }
            }
            for (auto const* binding :
                 {&layer->mask, &layer->color_map, &layer->metallic_roughness_map, &layer->metallic_map, &layer->normal_map}) {
                if (binding->image && (instance.mesh->texcoord_mask & (1U << binding->texcoord)) == 0) {
                    throw std::invalid_argument("A masked overlay requires its texture coordinate sets on the mesh.");
                }
            }
        }
    }
}

MaterialTextures::Publication MaterialTextures::prepare(std::span<SceneInstance const> const instances, unsigned stream_cpu_mib) {
    bool const           streaming = stream_cpu_mib != 0;
    std::vector<Request> requests;
    Publication          publication;
    publication.streaming = streaming;
    // Keep shader indices when the same keys occur in a different draw order.
    // Static animation rows must still own the prefix in discovery order so
    // a later animated UV edit can rebuild it without rewriting static rows.
    auto const*       previous = current_.bindings.get();
    std::vector<bool> used(previous ? previous->records.size() : 0U);
    std::size_t       distinct = 0;
    unsigned          next_static = 1;
    auto const        add = [&](assets::SurfaceMaterial const& material, assets::TextureBinding const& binding,
                                TextureColorSpace const color_space, bool const normal) {
        if (binding.image == nullptr) {
            return;
        }
        auto const key = texture_key(binding, color_space);
        if (key.compression == assets::TextureCompression::BC5 && (!normal || key.color_space != TextureColorSpace::Linear)) {
            throw std::invalid_argument("BC5 requires a linear normal-map binding.");
        }
        auto const [position, inserted] = publication.slots.try_emplace(key);
        auto&      pin = position->second.pin;
        auto const reason = streaming ? mip_pin(material, binding, key) : MaterialMipPin::ViewPolicy;
        pin = std::max(pin, reason);
        if (inserted) {
            if (requests.size() == slot_count - 1U) {
                auto const message = std::format("The bindless heap reserves {} material texture views per scene.", slot_count - 1U);
                throw std::length_error(message);
            }
            requests.push_back({.image = binding.image, .key = key});
        }
    };
    for (auto const& instance : instances) {
        auto const& material = instance.material;
        visit_material_bindings(material, [&](auto const& binding, TextureColorSpace space, bool normal) {
            bool const metallic_roughness =
                &binding == &material.metallic_roughness_texture || &binding == &material.metallic_texture ||
                (material.masked_layer &&
                 (&binding == &material.masked_layer->metallic_roughness_map || &binding == &material.masked_layer->metallic_map)) ||
                (material.masked_layer2 &&
                 (&binding == &material.masked_layer2->metallic_roughness_map || &binding == &material.masked_layer2->metallic_map));
            if ((binding.compression == assets::TextureCompression::BC4 && &binding != &material.occlusion_texture) ||
                (binding.compression == assets::TextureCompression::BC5MetallicRoughness && !metallic_roughness))
                throw std::invalid_argument("Incompatible packed material channels.");
            add(material, binding, space, normal);
            if (!previous)
                return;
            auto const match = previous->indices.find(binding_key(binding, space));
            if (match == previous->indices.end()) {
                previous = nullptr;
                return;
            }
            auto const index = match->second;
            if (!used[index]) {
                used[index] = true;
                ++distinct;
            }
            if (instance.animation_source_row && index >= next_static) {
                if (index != next_static)
                    previous = nullptr;
                ++next_static;
            }
        });
    }

    publication.entries.resize(std::max(current_.entries.size(), requests.size() + 1U));
    for (unsigned index = 1U; index < current_.entries.size(); ++index) {
        auto const& old = current_.entries[index];
        if (old) {
            if (auto const match = publication.slots.find(old->key); match != publication.slots.end()) {
                publication.entries[index] = old;
                match->second.index = index;
            }
        }
    }

    struct Pending {
        unsigned slot;
        Request  request;
        bool     stream;
    };
    std::vector<Pending> pending;
    unsigned             free_slot = 1U;
    for (auto const& request : requests) {
        auto& [slot, pin] = publication.slots.at(request.key);
        if (slot == 0U) {
            while (publication.entries[free_slot]) {
                ++free_slot;
            }
            slot = free_slot++;
        }
        bool const stream = pin == MaterialMipPin::None;
        if (stream) {
            if (auto shared = resources_.find_stream(request.key)) {
                auto const old = current_.streams.find(slot);
                if (old != current_.streams.end() && old->second.stream == shared) {
                    publication.streams.emplace(slot, old->second);
                } else {
                    publication.streams.emplace(slot, Publication::StreamView{shared, shared->attach()});
                }
                publication.entries[slot] = shared->resident;
                continue;
            }
        }
        if (auto shared = resources_.find_texture(request.key)) {
            auto const desc = shared->texture.resource->GetDesc();
            bool const full_only = request.key.compression != assets::TextureCompression::None &&
                                   ((desc.Width / 2) % 4 || (desc.Height / 2) % 4 || desc.Width < 8 || desc.Height < 8);
            if (!stream || full_only || (desc.Width <= coarse_material_extent && desc.Height <= coarse_material_extent)) {
                if (stream) {
                    pin = MaterialMipPin::CompleteTail;
                }
                publication.entries[slot] = std::move(shared);
                continue;
            }
        }
        pending.push_back({slot, request, stream});
    }

    auto const                                  cache = assets::derived_data_options();
    std::vector<assets::TextureProduct>         products;
    std::vector<graphics::SampledTextureUpload> uploads;
    std::vector<std::vector<core::TextureMip>>  suffixes;
    suffixes.reserve(pending.size());
    products.resize(pending.size());
    std::vector<std::size_t> discarded(pending.size());
    std::atomic_uint64_t     retained{};
    for (auto const& [slot, view] : publication.streams)
        retained += view.stream->product.bytes.size();

    uploads.reserve(pending.size());
    {
        TAJS_PROFILE_SCOPE_CATEGORY("Renderer.TextureProducts", diagnostics::Category::Asset);
        // Keep decoder scratch bounded. Each worker owns a product slot and
        // all descriptor assignment and GPU publication stay in source order.
        std::atomic_size_t next{};
        auto const         lanes = std::min<std::size_t>(pending.size(), 4);
        core::parallel_invoke(static_cast<unsigned>(lanes), [&] {
            for (;;) {
                auto const index = next.fetch_add(1, std::memory_order_relaxed);
                if (index >= pending.size())
                    return;
                auto const& request = pending[index].request;
                auto const& key = request.key;
                auto const  bytes = request.image->bytes();
                if (platform::is_hdr_image(bytes))
                    products[index] = assets::build_hdr_texture_product(platform::decode_hdr_image(bytes), key.mipmaps, key.max_dimension);
                else
                    products[index] = assets::cached_texture_product(bytes,
                                                                     {.color_space = key.color_space,
                                                                      .compression = key.compression,
                                                                      .generate_mips = key.mipmaps,
                                                                      .max_dimension = key.max_dimension},
                                                                     cache);
                // Keep only the upload suffix when a cold scene would retain
                // more decoded products than the CPU cache can accommodate.
                auto& product = products[index];
                if (pending[index].stream) {
                    auto const offset = product.mips[coarse_material_mip(product)].offset;
                    if (offset && retained.fetch_add(product.bytes.size()) + product.bytes.size() > (std::uint64_t{stream_cpu_mib} << 20)) {
                        retained.fetch_sub(product.bytes.size());
                        discarded[index] = offset;
                        product.bytes = std::vector<std::uint8_t>(product.bytes.begin() + offset, product.bytes.end());
                    }
                }
            }
        });
    }
    for (auto& upload : pending) {
        auto const& product = products[uploads.size()];
        auto        transfer = texture_product_upload(product, L"Scene material texture");
        if (upload.stream) {
            auto const first = coarse_material_mip(product);
            // A complete suffix needs neither demand tracking nor a retained CPU product.
            upload.stream = first != 0;
            if (!upload.stream) {
                publication.slots.at(upload.request.key).pin = MaterialMipPin::CompleteTail;
            }
            auto&      levels = suffixes.emplace_back(product.mips.begin() + first, product.mips.end());
            auto const offset = levels.front().offset;
            for (auto& level : levels) {
                level.offset -= offset;
            }
            transfer.mips = levels;
            transfer.bytes = transfer.bytes.subspan(offset - discarded[uploads.size()]);
        }
        publication.traffic.source_bytes += upload.request.image->bytes().size();
        publication.traffic.product_bytes += product.bytes.size() + discarded[uploads.size()];
        publication.traffic.uploaded_bytes += transfer.bytes.size();
        uploads.push_back(transfer);
    }
    std::vector<graphics::SampledTexture> textures;
    try {
        textures = graphics::upload_sampled_textures(device_, uploads);
    } catch (graphics::GpuResourceOutOfMemory const& error) {
        auto const stage =
            error.heap() == D3D12_HEAP_TYPE_UPLOAD ? MaterialTextureAllocationStage::Staging : MaterialTextureAllocationStage::Destination;
        throw MaterialTextureAllocationError(stage, error.what());
    }
    for (std::size_t index = 0U; index < pending.size(); ++index) {
        auto const& [slot, request, stream] = pending[index];
        RenderTexture entry{.source = request.image,
                            .key = request.key,
                            .texture = std::move(textures[index]),
                            .payload_bytes = uploads[index].bytes.size()};
        if (stream) {
            auto shared = std::make_shared<MaterialMipStream>();
            shared->product = std::move(products[index]);
            if (discarded[index]) {
                std::vector<std::uint8_t>().swap(shared->product.bytes);
                ++publication.traffic.cpu_evictions;
            }

            shared->coarse = std::make_shared<RenderTexture const>(std::move(entry));
            shared->resident = shared->coarse;
            resources_.remember_stream(request.key, shared);
            publication.streams.emplace(slot, Publication::StreamView{shared, shared->attach()});
            publication.entries[slot] = shared->coarse;
        } else {
            publication.entries[slot] = resources_.remember_texture(std::move(entry));
        }
    }
    publication.uploads = static_cast<unsigned>(pending.size());
    // A surviving texture keeps its descriptor above. Footprints, however,
    // belong to this publication and include the physical instance row.
    auto const footprint = [&](SceneInstance const& instance, RenderMaterialBindingKey const& key, unsigned index) {
        if (publication.streams.empty())
            return;
        auto const slot = publication.slots.at(key.texture).index;
        if (publication.streams.contains(slot))
            publication.footprints.push_back({static_cast<unsigned>(&instance - instances.data()), slot, index, key.transform.scale});
    };
    if (previous && distinct == previous->indices.size()) {
        publication.bindings = current_.bindings;
        publication.binding_buffer = current_.binding_buffer;
        if (!publication.streams.empty()) {
            for (auto const& instance : instances)
                visit_material_bindings(instance.material, [&](auto const& binding, TextureColorSpace space, bool) {
                    auto const key = binding_key(binding, space);
                    footprint(instance, key, previous->indices.at(key));
                });
        }
        return publication;
    }
    auto table = std::make_shared<Publication::BindingTable>();
    table->records.emplace_back();
    auto const bind = [&](SceneInstance const& instance) {
        visit_material_bindings(instance.material, [&](assets::TextureBinding const& binding, TextureColorSpace space, bool) {
            auto const key = binding_key(binding, space);
            if (table->records.size() >= std::numeric_limits<unsigned>::max() / sizeof(GpuTextureBinding)) {
                throw std::length_error("Material texture bindings exceed the GPU buffer size limit.");
            }
            auto const [position, inserted] = table->indices.try_emplace(key, static_cast<std::uint32_t>(table->records.size()));
            footprint(instance, key, position->second);
            if (!inserted) {
                return;
            }
            auto const cosine = std::cos(key.transform.rotation);
            auto const sine = std::sin(key.transform.rotation);
            // Translation and positive axis scaling change the footprint
            // while preserving tangent directions and handedness.
            bool const changes_frame = key.transform.rotation != 0.F || key.transform.scale[0] <= 0.F || key.transform.scale[1] <= 0.F;
            GpuTextureBinding gpu{.texture = publication.slots.at(key.texture).index,
                                  .sampler = key.sampler,
                                  .flags = (binding.texcoord == 1U ? 1U : 0U) |
                                           (binding.compression == assets::TextureCompression::BC5 ? 2U : 0U) | (changes_frame ? 4U : 0U),
                                  .filtering = static_cast<unsigned>(key.sampling.magnification) |
                                               (static_cast<unsigned>(key.sampling.minification) << 1U) |
                                               (static_cast<unsigned>(key.sampling.mipmaps) << 2U)};
            gpu.uv_row0 = {cosine * key.transform.scale[0], -sine * key.transform.scale[1], key.transform.offset[0]};
            gpu.uv_row1 = {sine * key.transform.scale[0], cosine * key.transform.scale[1], key.transform.offset[1]};
            // Streaming views may expose only the tail, even in a separate
            // allocation. Pinned resources expose the entire cooked product.
            if (auto const stream = publication.streams.find(gpu.texture); stream != publication.streams.end()) {
                auto const& level = stream->second.stream->product.mips.front();
                gpu.set_product_extent(level.width, level.height);
            } else {
                auto const desc = publication.entries[gpu.texture]->texture.resource->GetDesc();
                gpu.set_product_extent(static_cast<unsigned>(desc.Width), desc.Height);
            }
            table->records.push_back(gpu);
        });
    };
    // Static instance buffers store indices into the binding table. Assign their
    // indices first so animated UV keys cannot renumber unrelated materials.
    for (auto const& instance : instances)
        if (instance.animation_source_row)
            bind(instance);
    for (auto const& instance : instances)
        if (!instance.animation_source_row)
            bind(instance);
    publication.bindings = std::move(table);
    auto const bytes = std::as_bytes(std::span(publication.bindings->records));
    if (current_.bindings && std::ranges::equal(bytes, std::as_bytes(std::span(current_.bindings->records)))) {
        publication.binding_buffer = current_.binding_buffer;
    } else {
        graphics::StaticBufferUpload const upload{.bytes = bytes,
                                                  .final_state = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE |
                                                                 D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE,
                                                  .name = L"Material texture bindings and UV transforms",
                                                  .subsystem = graphics::MemorySubsystem::Materials};
        publication.binding_buffer = graphics::upload_static_buffers(device_, std::span(&upload, 1U)).front();
    }
    return publication;
}

void MaterialTextures::write_descriptor(unsigned const index, RenderTexture const* entry) const {
    auto const slot = heap_.cpu(first_slot_ + index);
    if (entry) {
        // Restore glTF G (roughness) and B (metallic) for every shader and mip.
        constexpr UINT gb = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(
            D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_0, D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_0,
            D3D12_SHADER_COMPONENT_MAPPING_FROM_MEMORY_COMPONENT_1, D3D12_SHADER_COMPONENT_MAPPING_FORCE_VALUE_1);
        entry->texture.write_srv(
            device_.native(), slot,
            entry->key.compression == assets::TextureCompression::BC5MetallicRoughness ? gb : D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING);
        return;
    }
    constexpr D3D12_SHADER_RESOURCE_VIEW_DESC view{
        .Format = DXGI_FORMAT_R8G8B8A8_UNORM,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MostDetailedMip = 0U, .MipLevels = 1U, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}};
    device_.native().CreateShaderResourceView(nullptr, &view, slot);
}

void MaterialTextures::retiring_resources(Publication const& publication, std::vector<ID3D12Resource*>& resources) const {
    if (current_.binding_buffer && current_.binding_buffer != publication.binding_buffer) {
        resources.push_back(current_.binding_buffer.Get());
    }
    for (unsigned index = 1U; index < current_.entries.size(); ++index) {
        if (auto const& previous = current_.entries[index]; previous && previous != publication.entries[index]) {
            resources.push_back(previous->texture.resource.Get());
        }
    }
}

void MaterialTextures::publish(Publication publication) {
    if (current_.binding_buffer != publication.binding_buffer) {
        frame_layout::structured_view(device_.native(), publication.binding_buffer.Get(),
                                      static_cast<unsigned>(publication.bindings->records.size()), sizeof(GpuTextureBinding),
                                      heap_.cpu(frame_layout::material_bindings_srv));
    }
    for (unsigned index = 1U; index < publication.entries.size(); ++index) {
        auto const& entry = publication.entries[index];
        if (auto const* previous = index < current_.entries.size() ? current_.entries[index].get() : nullptr; entry.get() != previous) {
            write_descriptor(index, entry.get());
        }
    }
    while (publication.entries.size() > 1U && !publication.entries.back()) {
        publication.entries.pop_back();
    }
    mip_stats_.cpu_evictions += publication.traffic.cpu_evictions;
    mip_stats_.source_bytes += publication.traffic.source_bytes;
    mip_stats_.product_bytes += publication.traffic.product_bytes;
    mip_stats_.uploaded_bytes += publication.traffic.uploaded_bytes;
    mip_stats_.streamed = static_cast<unsigned>(publication.streams.size());
    if (!mip_stats_.streamed) {
        mip_stats_.memory_pressure = false;
        mip_stats_.mapped_tiles = mip_stats_.pressure_reduced = 0;
    }
    mip_stats_.pinned = mip_stats_.requests = mip_stats_.shared = mip_stats_.pending = mip_stats_.deferred = 0;
    mip_stats_.pin_counts = {};
    mip_stats_.chart_builds = mip_stats_.chart_cache_hits = 0;
    mip_stats_.chart_vertices = 0;
    mip_stats_.chart_build_ms = 0;
    mip_stats_.gpu_budget_blocked = mip_stats_.gpu_admission_blocked = 0;
    mip_stats_.requested_mip = mip_stats_.merged_mip = mip_stats_.admitted_mip = mip_stats_.resident_mip = 0;
    mip_stats_.coarser_than_requested = 0;
    mip_stats_.resident_bytes = mip_stats_.pending_bytes = mip_stats_.pinned_bytes = mip_stats_.cpu_chain_bytes = 0;

    for (unsigned slot = 1U; slot < publication.entries.size(); ++slot) {
        auto const& entry = publication.entries[slot];
        if (!entry)
            continue;
        mip_stats_.resident_bytes += entry->payload_bytes;
        auto const stream = publication.streams.find(slot);
        if (stream == publication.streams.end()) {
            ++mip_stats_.pinned;
            ++mip_stats_.pin_counts[static_cast<unsigned>(publication.slots.at(entry->key).pin)];
            mip_stats_.pinned_bytes += entry->payload_bytes;
        } else {
            mip_stats_.cpu_chain_bytes += stream->second.stream->product.bytes.size();
            if (auto const& coarse = stream->second.stream->coarse; coarse != entry)
                mip_stats_.resident_bytes += coarse->payload_bytes;
        }
    }
    release_mip_demand(&publication);
    current_ = std::move(publication);
}
std::vector<MaterialTextures::TextureFootprint> MaterialTextures::footprints() const {
    std::vector<TextureFootprint> result;
    for (unsigned slot = 1; slot < current_.entries.size(); ++slot) {
        auto const& entry = current_.entries[slot];
        if (!entry)
            continue;
        auto const&                             tex = entry->texture;
        auto const                              desc = tex.resource->GetDesc();
        std::size_t                             fallback = 0;
        std::optional<TextureFootprint::Stream> stream;
        if (auto it = current_.streams.find(slot); it != current_.streams.end()) {
            auto const& view = it->second;
            // A peer may have changed the shared backing since this view
            // last published its descriptor.
            stream = TextureFootprint::Stream{view.demand->requested, view.demand->admitted, view.stream->mip(*entry)};
            auto const& coarse = view.stream->coarse;
            if (coarse != entry)
                fallback = coarse->payload_bytes;
        }
        result.push_back({slot, static_cast<unsigned>(desc.Width), desc.Height, static_cast<unsigned>(tex.srv_format), tex.mip_levels,
                          tex.first_mip, tex.mapped_tiles, entry->source ? entry->source->bytes().size() : 0, entry->payload_bytes,
                          fallback, stream, current_.slots.at(entry->key).pin});
    }
    return result;
}
} // namespace tajs::renderer
