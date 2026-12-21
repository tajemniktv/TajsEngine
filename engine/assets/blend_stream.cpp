#include "engine/assets/blend_stream.h"
#include "engine/assets/gltf.h"
#include "engine/assets/density_grid.h"
#include "engine/assets/material_edit.h"
#include "engine/assets/texture_product.h"
#include "engine/platform/image.h"
#include "engine/platform/mapped_file.h"

#include <nlohmann/json.hpp>

#include <array>
#include <cmath>
#include <string>
#include <stdexcept>
#include <unordered_map>

namespace tajs::assets {
namespace {
using Json = nlohmann::json;
namespace fs = std::filesystem;
constexpr std::size_t chunk_limit = 64U << 20;
constexpr std::size_t index_limit = 256U << 20;

std::size_t number(Json const& value) {
    if (!value.is_number_unsigned()) {
        throw std::invalid_argument("Blender stream offset or length is not an unsigned integer.");
    }
    return value.get<std::size_t>();
}

// Expand only descriptors. The shared model decoder reads attributes straight
// from the external chunk mappings, including clips and shared mesh instances.
void decode_streams(Json& index) {
    auto&                    buffers = index["buffers"] = Json::array();
    auto&                    views = index["bufferViews"] = Json::array();
    auto&                    accessors = index["accessors"] = Json::array();
    std::vector<std::size_t> lengths;
    for (auto const& chunk : index.at("chunks")) {
        auto const size = number(chunk);
        if (!size || size > chunk_limit) {
            throw std::invalid_argument("Invalid Blender geometry chunk length.");
        }
        buffers.push_back({{"uri", "geometry-" + std::to_string(lengths.size()) + ".tbc"}, {"byteLength", size}});
        lengths.push_back(size);
    }
    constexpr char const* types[] = {"", "SCALAR", "VEC2", "VEC3", "VEC4"};
    for (auto const& entry : index.at("streams")) {
        auto const chunk = number(entry.at(0)), offset = number(entry.at(1)), count = number(entry.at(2)), width = number(entry.at(3));
        auto const indices = entry.at(4).get<bool>();
        if (chunk >= lengths.size() || offset % 4 || offset > lengths[chunk] || !count || width < 1 || width > 4 ||
            (indices && width != 1) || count > (lengths[chunk] - offset) / (4 * width)) {
            throw std::invalid_argument("Blender attribute exceeds its geometry chunk.");
        }
        accessors.push_back(
            {{"bufferView", views.size()}, {"count", count}, {"type", types[width]}, {"componentType", indices ? 5125 : 5126}});
        views.push_back({{"buffer", chunk}, {"byteOffset", offset}, {"byteLength", count * width * 4}});
    }
    index.erase("streams");
    index.erase("chunks");
}

void decode_lights(Json& index, Json const& lights) {
    if (lights.empty()) {
        return;
    }
    auto& records = index["extensions"]["KHR_lights_punctual"]["lights"] = Json::array();
    for (auto const& light : lights) {
        auto const kind = light.at("kind").get<std::string>();
        if (kind != "AREA" && kind != "SUN" && kind != "POINT" && kind != "SPOT") {
            throw std::invalid_argument("Unknown Blender light kind.");
        }
        // Use the common light index for animation bindings. Aperture data
        // belongs to the native area component and is applied after decoding.
        Json record{{"name", light.at("name")},
                    {"color", light.at("color")},
                    {"intensity", light.at("intensity")},
                    {"type", kind == "SUN"    ? "directional"
                             : kind == "SPOT" ? "spot"
                                              : "point"}};
        if (kind == "SPOT") {
            record["spot"] = {{"innerConeAngle", light.at("inner")}, {"outerConeAngle", light.at("outer")}};
        }
        records.push_back(std::move(record));
    }
    for (auto& obj : index.at("nodes")) {
        if (obj.contains("light")) {
            auto const slot = number(obj.at("light"));
            if (slot >= lights.size()) {
                throw std::invalid_argument("Blender node has an invalid light binding.");
            }
            obj["extensions"]["KHR_lights_punctual"]["light"] = slot;
            obj.erase("light");
        }
    }
}

std::shared_ptr<SurfaceMaterial const> volume_boundary(Json const& data) {
    auto const          lower = data.at("lower").get<std::array<float, 3>>();
    auto const          upper = data.at("upper").get<std::array<float, 3>>();
    auto const          color = data.at("color").get<std::array<float, 3>>();
    auto const          g = data.at("anisotropy").get<float>();
    DirectX::XMFLOAT4X4 transform{};
    transform._44 = 1;
    for (unsigned i = 0; i < 3; ++i) {
        if (!(upper[i] > lower[i]) || !(color[i] >= 0 && color[i] <= 1)) {
            throw std::invalid_argument("Invalid Blender volume bounds or scattering color.");
        }
        transform.m[i][i] = 1.F / (upper[i] - lower[i]);
        transform.m[3][i] = -lower[i] * transform.m[i][i];
    }
    if (!(std::abs(g) < 1) || data.at("density").size() != 32 * 32 * 32) {
        throw std::invalid_argument("Invalid Blender volume phase or grid size.");
    }
    auto grid = std::make_shared<DensityGrid const>(DensityGrid::Extent{32, 32, 32}, data.at("density").get<std::vector<float>>());
    auto field = std::make_shared<DensityField const>(DensityField{std::move(grid), transform});
    validate_density_field(*field);
    auto surface = std::make_shared<SurfaceMaterial>();
    surface->null_interface = true;
    surface->medium_interface = true;
    surface->base_color = {1, 1, 1};
    surface->transmission = 1;
    surface->specular_factor = 0;
    surface->medium_inside_density = std::move(field);
    surface->medium_inside_scattering = {color[0], color[1], color[2]};
    // A standalone Volume Scatter node contributes no absorption.
    surface->medium_inside_anisotropy = g;
    return surface;
}

std::string scene_document(Json index, Json const& lights) {
    decode_streams(index);
    index["asset"] = {{"version", "2.0"}};
    index["nodes"] = std::move(index.at("objects"));
    index.erase("objects");
    index["scenes"] = Json::array({Json{{"nodes", std::move(index.at("roots"))}}});
    index["scene"] = 0;
    index.erase("roots");
    index.erase("lights");
    decode_lights(index, lights);
    index["extensionsUsed"] = {
        "KHR_node_visibility",        "KHR_lights_punctual",     "KHR_texture_transform",          "KHR_materials_ior",
        "KHR_materials_transmission", "KHR_materials_clearcoat", "KHR_materials_emissive_strength"};
    for (auto const& image : index.at("images")) {
        auto const uri = image.at("uri").get<std::string>();
        if (uri.empty() || uri == "." || uri == ".." || uri.find_first_of("/\\:%") != std::string::npos ||
            uri.find(char{}) != std::string::npos) {
            throw std::invalid_argument("Blender stream texture must be a staged file.");
        }
    }
    return index.dump();
}

// The bridge stages separate images per role and flips mesh V. Its tangent
// images, including Cycles bakes, still encode Blender's original +V axis.
void convert_blender_normals(ModelSource& model) {
    std::unordered_map<ImageAsset const*, std::shared_ptr<ImageAsset const>> converted;
    for (auto const& material : model.material_sources) {
        if (material.surface && material.surface->normal_texture.image) {
            converted.try_emplace(material.surface->normal_texture.image.get());
        }
    }
    if (converted.empty()) {
        return;
    }
    for (auto& image : model.images) {
        auto it = converted.find(image.image.get());
        if (it == converted.end()) {
            continue;
        }
        auto pixels = platform::decode_texture_image(image.image->bytes());
        reflect_normal_map_v(pixels, false);
        it->second = std::make_shared<ImageAsset const>(ImageAsset::imported(platform::encode_texture_png(pixels)));
        image.image = it->second;
    }
    // The shared decoder can reference one material from many primitives.
    using Surface = std::shared_ptr<SurfaceMaterial const>;
    std::unordered_map<Surface, Surface> surfaces;
    for (auto& material : model.material_sources) {
        if (!material.surface) {
            continue;
        }
        auto [entry, fresh] = surfaces.try_emplace(material.surface, material.surface);
        if (!fresh) {
            material.surface = entry->second;
            continue;
        }
        auto const& surface = *material.surface;
        for (std::size_t slot = 0; slot < material_texture_count; ++slot) {
            auto const property = static_cast<MaterialProperty>(static_cast<unsigned>(MaterialProperty::BaseColorTexture) + slot);
            if (property != MaterialProperty::NormalTexture && converted.contains(material_texture(surface, property).image.get())) {
                throw std::invalid_argument("Blender stream must stage tangent normal images separately from other roles.");
            }
        }
        if (auto const& image = surface.normal_texture.image) {
            auto const& replacement = converted.at(image.get());
            if (!replacement) {
                throw std::invalid_argument("Blender stream normal image is missing from its inventory.");
            }
            auto copy = std::make_shared<SurfaceMaterial>(surface);
            copy->normal_texture.image = replacement;
            entry->second = std::move(copy);
            material.surface = entry->second;
        }
    }
}
}

ModelSource load_blend_stream(fs::path const& path, ModelImportOptions options) {
    platform::MappedFile const file(path);
    auto const                 bytes = file.bytes();
    if (bytes.empty() || bytes.size() > index_limit) {
        throw std::invalid_argument("Invalid Blender scene index length.");
    }
    auto index = Json::parse(bytes.begin(), bytes.end());
    if (index.at("format") != "tajs.blender.stream" || index.at("version") != 1) {
        throw std::invalid_argument("Unsupported Blender scene stream.");
    }
    auto const                                                              lights = std::move(index.at("lights"));
    std::unordered_map<std::size_t, std::shared_ptr<SurfaceMaterial const>> volumes;
    std::unordered_map<std::size_t, std::vector<std::string>>               omissions;
    for (std::size_t i = 0; i < index["materials"].size(); ++i) {
        auto& material = index["materials"][i];
        if (auto omitted = material.find("tajsOmittedBindings"); omitted != material.end()) {
            omissions.emplace(i, omitted->get<std::vector<std::string>>());
            material.erase(omitted);
        }
        if (auto volume = material.find("tajsVolume"); volume != material.end()) {
            volumes.emplace(i, volume_boundary(*volume));
            material.erase(volume);
        }
    }
    auto const document = scene_document(std::move(index), lights);
    auto       result =
        decode_model_document(path, {reinterpret_cast<std::uint8_t const*>(document.data()), document.size()}, {}, false, options);
    if (result.lights.size() != lights.size()) {
        throw std::runtime_error("Blender light count mismatch.");
    }
    for (std::size_t i = 0; i < lights.size(); ++i) {
        auto const& source = lights.at(i);
        auto&       light = result.lights[i];
        light.shadows = source.at("shadows").get<bool>();
        if (source.at("kind") == "AREA") {
            light.kind = ModelLightSource::Kind::Area;
            light.width_m = source.at("width").get<float>();
            light.height_m = source.at("height").get<float>();
            light.ellipse = source.at("ellipse").get<bool>();
            light.outer_cone_radians = source.at("outer").get<float>();
            if (!std::isfinite(light.width_m) || !std::isfinite(light.height_m) || light.width_m <= 0 || light.height_m <= 0) {
                throw std::invalid_argument("Invalid Blender area light dimensions.");
            }
        }
    }
    for (auto& material : result.material_sources) {
        if (material.source_index) {
            if (auto const it = omissions.find(*material.source_index); it != omissions.end()) {
                material.missing_bindings = it->second;
                result.diagnostics.push_back("Blender material " + material.name +
                                             " has incomplete shader inputs. Review saved bindings before replacing them.");
            }
            if (auto const it = volumes.find(*material.source_index); it != volumes.end()) {
                material.surface = it->second;
            }
        }
    }
    convert_blender_normals(result);
    result.format = ModelFormat::Blend;
    return result;
}
} // namespace tajs::assets
