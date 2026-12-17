#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/assets/surface_material.h"
#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace tajs::renderer {
// Camera only. Keep the original source for cast shadows, probes and ray queries.
// The caller supplies orthographic coverage and signed object normals from
// the shared surface pass, so lights and environment never enter this atlas.
class LayeredImpostor {
public:
    LayeredImpostor(unsigned side, unsigned layers) : side_(side), layers_(layers) {
        if (!side || side > 4096 || !layers || layers > 16 || side * layers > 16384)
            throw std::invalid_argument("Invalid impostor atlas dimensions");
        for (auto const& image : {coverage_, normals_}) {
            auto& data = image->encoded;
            data.resize(18);
            data[2] = 2;
            data[12] = static_cast<uint8_t>(side);
            data[13] = static_cast<uint8_t>(side >> 8);
            data[14] = static_cast<uint8_t>(side * layers);
            data[15] = static_cast<uint8_t>((side * layers) >> 8);
            data[16] = 32;
            data[17] = 0x28;
            data.reserve(18 + 4 * side * side * layers);
        }
        mesh_->texcoord_mask = 1;
    }

    template <class Id> void append(float half_extent, float z, std::span<Id const> ids, Id source, std::span<float const> normals) {
        if (count_ >= layers_ || ids.size() != side_ * side_ || normals.size() != 4 * ids.size() || !(half_extent > 0) ||
            !std::isfinite(half_extent) || !std::isfinite(z) || (count_ && mesh_->max.x != half_extent))
            throw std::invalid_argument("Invalid impostor layer");
        auto encode = [](float v) { return static_cast<uint8_t>(std::lround(255.F * std::clamp(.5F + .5F * v, 0.F, 1.F))); };
        for (size_t i = 0; i < ids.size(); ++i) {
            bool const covered = ids[i] == source;
            coverage_->encoded.insert(coverage_->encoded.end(), {255, 255, 255, static_cast<uint8_t>(covered ? 255 : 0)});
            // TGA stores BGRA. The card frame is (+X,+Y,-Z).
            normals_->encoded.insert(normals_->encoded.end(),
                                     {encode(covered ? -normals[4 * i + 2] : 1), encode(covered ? normals[4 * i + 1] : 0),
                                      encode(covered ? normals[4 * i] : 0), 255});
        }
        auto const first = 4 * count_;
        for (unsigned i = 0; i < 4; ++i) {
            float const u = float(i % 2), v = float(i / 2);
            mesh_->vertices.push_back({.position = {(2 * u - 1) * half_extent, (1 - 2 * v) * half_extent, z},
                                       .normal = {0, 0, -1},
                                       .uv = {u, (float(count_) + v) / float(layers_)},
                                       .tangent = {1, 0, 0, -1}});
        }
        mesh_->indices.insert(mesh_->indices.end(), {first, first + 1, first + 2, first + 2, first + 1, first + 3});
        mesh_->min = {-half_extent, -half_extent, count_ ? std::min(mesh_->min.z, z) : z};
        mesh_->max = {half_extent, half_extent, count_ ? std::max(mesh_->max.z, z) : z};
        ++count_;
    }

    void apply(std::shared_ptr<assets::MeshAsset const>& mesh, assets::SurfaceMaterial& material) const {
        if (count_ != layers_ || material.base_color_texture.image || material.normal_texture.image || material.alpha_blend)
            throw std::invalid_argument("Layered coverage requires a complete bake and uniform substrate");
        mesh = mesh_;
        material.base_color_texture = {};
        material.normal_texture = {};
        material.normal_scale = 1.F;
        material.base_color_texture.image = coverage_;
        material.normal_texture.image = normals_;
        material.normal_texture.color_space = assets::TextureColorSpace::Linear;
        for (auto* binding : {&material.base_color_texture, &material.normal_texture}) {
            // Filtering across sparse layers erases small leaves at distance.
            binding->generate_mips = false;
            binding->sampling.mipmaps = assets::TextureMipFilter::None;
            binding->address_u = binding->address_v = assets::TextureAddress::Clamp;
        }
        material.alpha_cutoff = .5F;
    }

private:
    unsigned                            side_, layers_, count_ = 0;
    std::shared_ptr<assets::MeshAsset>  mesh_ = std::make_shared<assets::MeshAsset>();
    std::shared_ptr<assets::ImageAsset> coverage_ = std::make_shared<assets::ImageAsset>(),
                                        normals_ = std::make_shared<assets::ImageAsset>();
};
}
