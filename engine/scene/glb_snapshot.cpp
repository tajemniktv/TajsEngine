#include "engine/scene/glb_snapshot.h"

#include "engine/platform/atomic_file.h"
#include "engine/platform/image.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <format>
#include <limits>
#include <map>
#include <ostream>
#include <stdexcept>

namespace tajs::scene {
namespace {
using namespace DirectX;
using Json = nlohmann::json;
using assets::MeshVertex;
static_assert(std::endian::native == std::endian::little);
constexpr std::size_t max_file_size = std::numeric_limits<std::uint32_t>::max();

int wrapping(assets::TextureAddress mode) {
    return mode == assets::TextureAddress::Clamp ? 33071 : mode == assets::TextureAddress::Mirror ? 33648 : 10497;
}

int min_filter(assets::TextureBinding const& binding) {
    auto const mip = binding.sampling.mipmaps;
    int const  first = !binding.generate_mips || mip == assets::TextureMipFilter::None ? 9728
                       : mip == assets::TextureMipFilter::Nearest                      ? 9984
                                                                                       : 9986;
    return first + (binding.sampling.minification == assets::TextureFilter::Linear ? 1 : 0);
}

struct Glb {
    Json data{
        {"asset", {{"version", "2.0"}, {"generator", "TajsEngine"}}}, {"scene", 0}, {"scenes", Json::array({{{"nodes", Json::array()}}})}};
    std::vector<std::byte>                                           binary;
    std::map<std::pair<assets::ImageAsset const*, int>, std::size_t> images;

    void extension(std::string_view name) {
        auto& used = data["extensionsUsed"];
        if (std::ranges::none_of(used, [&](Json const& entry) { return entry.get_ref<std::string const&>() == name; })) {
            used.push_back(name);
        }
    }

    std::size_t view(std::span<std::byte const> bytes, unsigned target = 0, unsigned stride = 0) {
        if (binary.size() + bytes.size() + 3 > max_file_size) {
            throw std::length_error("The GLB snapshot exceeds the 32-bit file size limit.");
        }
        Json descriptor{{"buffer", 0}, {"byteOffset", binary.size()}, {"byteLength", bytes.size()}};
        if (target) {
            descriptor["target"] = target;
        }
        if (stride) {
            descriptor["byteStride"] = stride;
        }
        binary.insert(binary.end(), bytes.begin(), bytes.end());
        while (binary.size() % 4) {
            binary.push_back(std::byte{});
        }
        data["bufferViews"].push_back(std::move(descriptor));
        return data["bufferViews"].size() - 1;
    }

    Json texture(assets::TextureBinding const& binding, bool color) {
        // glTF reads base and emissive maps in sRGB and data maps linearly.
        auto const space = binding.color_space;
        int const  conversion = color && space == assets::TextureColorSpace::Linear  ? 1
                                : !color && space == assets::TextureColorSpace::SRgb ? -1
                                                                                     : 0;
        auto const [image, added] = images.try_emplace({binding.image.get(), conversion}, images.size());
        if (added) {
            auto pixels = platform::decode_texture_image(binding.image->bytes());
            if (conversion) {
                for (std::size_t i = 0; i < pixels.pixels.size(); ++i) {
                    if (i % 4 == 3) {
                        continue;
                    }
                    double const v = pixels.pixels[i] / 255.;
                    double const mapped = conversion > 0 ? (v <= .0031308 ? 12.92 * v : 1.055 * std::pow(v, 1. / 2.4) - .055)
                                                         : (v <= .04045 ? v / 12.92 : std::pow((v + .055) / 1.055, 2.4));
                    pixels.pixels[i] = static_cast<std::uint8_t>(std::lround(255 * mapped));
                }
            }
            auto const png = platform::encode_texture_png(pixels);
            data["images"].push_back({{"bufferView", view(std::as_bytes(std::span(png)))}, {"mimeType", "image/png"}});
        }
        auto const index = data["textures"].size();
        data["samplers"].push_back({{"wrapS", wrapping(binding.address_u)},
                                    {"wrapT", wrapping(binding.address_v)},
                                    {"magFilter", binding.sampling.magnification == assets::TextureFilter::Linear ? 9729 : 9728},
                                    {"minFilter", min_filter(binding)}});
        data["textures"].push_back({{"source", image->second}, {"sampler", index}});
        Json info{{"index", index}, {"texCoord", binding.texcoord}};
        if (auto const& t = binding.transform; t != assets::TextureTransform{}) {
            extension("KHR_texture_transform");
            info["extensions"]["KHR_texture_transform"] = {{"offset", t.offset}, {"scale", t.scale}, {"rotation", t.rotation}};
        }
        return info;
    }

    std::size_t material(assets::SurfaceMaterial const& source) {
        auto const& c = source.base_color;
        Json        pbr{{"baseColorFactor", {c.x, c.y, c.z, source.opacity}},
                        {"metallicFactor", source.metallic},
                        {"roughnessFactor", source.roughness}};
        if (source.base_color_texture.image) {
            pbr["baseColorTexture"] = texture(source.base_color_texture, true);
        }
        if (source.metallic_texture.image)
            throw std::invalid_argument(
                "GLB snapshots require metallic and roughness to share a packed texture. Check their mappings, dimensions and mip settings.");
        if (source.metallic_roughness_texture.image) {
            pbr["metallicRoughnessTexture"] = texture(source.metallic_roughness_texture, false);
        }
        Json result{{"pbrMetallicRoughness", std::move(pbr)}, {"doubleSided", source.double_sided}};
        if (source.normal_texture.image) {
            result["normalTexture"] = texture(source.normal_texture, false);
            result["normalTexture"]["scale"] = source.normal_scale;
        }
        if (source.occlusion_texture.image) {
            result["occlusionTexture"] = texture(source.occlusion_texture, false);
            result["occlusionTexture"]["strength"] = source.occlusion_strength;
        }
        if (source.emissive_texture.image) {
            result["emissiveTexture"] = texture(source.emissive_texture, true);
        }
        auto const& e = source.emission;
        float const factor = std::max({1.F, e.x, e.y, e.z});
        result["emissiveFactor"] = {e.x / factor, e.y / factor, e.z / factor};
        if (factor * source.emission_strength != 1.F) {
            extension("KHR_materials_emissive_strength");
            result["extensions"]["KHR_materials_emissive_strength"] = {{"emissiveStrength", factor * source.emission_strength}};
        }
        if (source.unlit) {
            extension("KHR_materials_unlit");
            result["extensions"]["KHR_materials_unlit"] = Json::object();
        }
        if (source.alpha_blend) {
            result["alphaMode"] = "BLEND";
        } else if (source.alpha_cutoff > 0) {
            result["alphaMode"] = "MASK";
            result["alphaCutoff"] = source.alpha_cutoff;
        }
        data["materials"].push_back(std::move(result));
        return data["materials"].size() - 1;
    }

    void section(EvaluatedStaticMeshSection const& row) {
        auto const& mesh = *row.mesh;
        if (mesh.indices.empty() || mesh.indices.size() % 3 ||
            std::ranges::any_of(mesh.indices, [&](unsigned i) { return i >= mesh.vertices.size(); })) {
            throw std::invalid_argument("A GLB snapshot requires complete indexed triangles.");
        }
        // Bake the full affine placement, including shear. Mirroring Z converts
        // engine world space to glTF. Flip winding and tangent signs exactly once.
        auto const model = XMLoadFloat4x4(&row.transform) * XMMatrixScaling(1, 1, -1);
        auto const determinant = XMVectorGetX(XMMatrixDeterminant(model));
        if (determinant == 0 || !std::isfinite(determinant)) {
            throw std::invalid_argument("Cannot export a singular GLB placement.");
        }
        auto const normal_matrix = XMMatrixTranspose(XMMatrixInverse(nullptr, model));
        auto       indices = mesh.indices;
        if (determinant < 0) {
            for (std::size_t i = 0; i < indices.size(); i += 3) {
                std::swap(indices[i + 1], indices[i + 2]);
            }
        }
        auto vertex_data = mesh.vertices;
        auto minimum = XMVectorReplicate(std::numeric_limits<float>::max());
        auto maximum = -minimum;
        bool normals = true, tangents = true;
        for (auto& vertex : vertex_data) {
            auto const p = XMVector3TransformCoord(XMLoadFloat3(&vertex.position), model);
            auto const n = XMVector3Normalize(XMVector3TransformNormal(XMLoadFloat3(&vertex.normal), normal_matrix));
            auto const raw = XMVector3TransformNormal(XMLoadFloat4(&vertex.tangent), model);
            auto const t = XMVector3Normalize(raw - n * XMVector3Dot(n, raw));
            minimum = XMVectorMin(minimum, p);
            maximum = XMVectorMax(maximum, p);
            normals &= XMVectorGetX(XMVector3LengthSq(n)) > .99F;
            tangents &= XMVectorGetX(XMVector3LengthSq(t)) > .99F && std::abs(vertex.tangent.w) == 1;
            XMStoreFloat3(&vertex.position, p);
            XMStoreFloat3(&vertex.normal, n);
            XMStoreFloat4(&vertex.tangent, XMVectorSetW(t, determinant < 0 ? -vertex.tangent.w : vertex.tangent.w));
            if (!std::ranges::all_of(std::bit_cast<std::array<float, 18>>(vertex), [](float v) { return std::isfinite(v); })) {
                throw std::invalid_argument("GLB vertex attributes must be finite.");
            }
            XMStoreFloat4(&vertex.color, XMVectorSaturate(XMLoadFloat4(&vertex.color)));
        }
        auto const vertex_view = view(std::as_bytes(std::span(vertex_data)), 34962, sizeof(MeshVertex));
        Json       attributes = Json::object();
        auto const add = [&](char const* name, char const* type, std::size_t offset) {
            attributes[name] = data["accessors"].size();
            data["accessors"].push_back({{"bufferView", vertex_view},
                                         {"componentType", 5126},
                                         {"type", type},
                                         {"count", vertex_data.size()},
                                         {"byteOffset", offset}});
        };
        add("POSITION", "VEC3", offsetof(MeshVertex, position));
        XMFLOAT3 lo{}, hi{};
        XMStoreFloat3(&lo, minimum);
        XMStoreFloat3(&hi, maximum);
        data["accessors"].back()["min"] = {lo.x, lo.y, lo.z};
        data["accessors"].back()["max"] = {hi.x, hi.y, hi.z};
        if (normals) {
            add("NORMAL", "VEC3", offsetof(MeshVertex, normal));
            if (tangents) {
                add("TANGENT", "VEC4", offsetof(MeshVertex, tangent));
            }
        }
        if (mesh.texcoord_mask) {
            add("TEXCOORD_0", "VEC2", offsetof(MeshVertex, uv));
        }
        if (mesh.texcoord_mask & 2U) {
            add("TEXCOORD_1", "VEC2", offsetof(MeshVertex, uv1));
        }
        add("COLOR_0", "VEC4", offsetof(MeshVertex, color));
        auto const index_view = view(std::as_bytes(std::span(indices)), 34963);
        auto const index = data["accessors"].size();
        data["accessors"].push_back({{"bufferView", index_view}, {"componentType", 5125}, {"type", "SCALAR"}, {"count", indices.size()}});
        Json       primitive{{"attributes", std::move(attributes)}, {"indices", index}, {"material", material(row.material)}};
        auto const name = std::format("{} [{}:{}]", mesh.source_mesh_name.empty() ? "Mesh" : mesh.source_mesh_name, row.id, row.primitive);
        auto const node = data["nodes"].size();
        data["meshes"].push_back({{"name", name}, {"primitives", Json::array({std::move(primitive)})}});
        data["nodes"].push_back(
            {{"name", name}, {"mesh", node}, {"extras", {{"tajs_entity", std::to_string(row.id)}, {"tajs_primitive", row.primitive}}}});
        data["scenes"][0]["nodes"].push_back(node);
    }

    void write(std::ostream& out) {
        data["buffers"] = Json::array({{{"byteLength", binary.size()}}});
        auto json = data.dump();
        while (json.size() % 4) {
            json.push_back(' ');
        }
        auto const size = 28U + json.size() + binary.size();
        if (size > max_file_size) {
            throw std::length_error("The GLB snapshot exceeds the 32-bit file size limit.");
        }
        auto const word = [&](std::uint32_t value) { out.write(reinterpret_cast<char const*>(&value), sizeof(value)); };
        word(0x46546C67);
        word(2);
        word(static_cast<std::uint32_t>(size));
        word(static_cast<std::uint32_t>(json.size()));
        word(0x4E4F534A);
        out.write(json.data(), static_cast<std::streamsize>(json.size()));
        word(static_cast<std::uint32_t>(binary.size()));
        word(0x004E4942);
        out.write(reinterpret_cast<char const*>(binary.data()), static_cast<std::streamsize>(binary.size()));
    }
};
} // namespace

GlbSnapshotStats export_glb_snapshot(RenderWorldSnapshot const& world, std::filesystem::path const& destination) {
    if (destination.extension() != L".glb" || destination.filename().native().find(L':') != std::wstring::npos ||
        std::filesystem::exists(destination)) {
        throw std::invalid_argument("Choose a new .glb file. Existing destinations cannot be overwritten.");
    }
    Glb              output;
    GlbSnapshotStats stats;
    for (auto const& row : world.sections) {
        if (!row.mesh || row.mesh->topology != assets::MeshTopology::Triangles) {
            ++stats.skipped_nontriangles;
            continue;
        }
        output.section(row);
        ++stats.sections;
        stats.triangles += row.mesh->indices.size() / 3;
    }
    if (!stats.sections) {
        throw std::invalid_argument("The Scene has no visible triangle sections to export.");
    }
    stats.images = output.images.size();
    platform::write_atomic_file(destination, [&](std::ostream& out) { output.write(out); }, platform::FilePublication::CreateNew);
    return stats;
}
} // namespace tajs::scene
