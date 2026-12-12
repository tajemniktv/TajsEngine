#include "engine/core/diagnostics/diagnostics.h"
#include "engine/assets/gltf.h"
#include "engine/assets/gltf_codecs.h"
#include "engine/assets/material_edit.h"
#include "engine/core/log.h"
#include "engine/platform/texture_container.h"
#include "engine/platform/image.h"
#include "engine/platform/hdr_image.h"

#pragma warning(push, 0)
#define CGLTF_IMPLEMENTATION
#include <cgltf/cgltf.h>
#pragma warning(pop)

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <fstream>
#include <limits>
#include <numeric>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace tajs::assets {
namespace {
using namespace DirectX;
using Bytes = std::vector<std::uint8_t>;

constexpr std::size_t max_payload_bytes = 1ULL << 30;
constexpr std::size_t max_vertices = max_payload_bytes / sizeof(MeshVertex);
constexpr std::size_t max_indices = max_payload_bytes / sizeof(std::uint32_t);

std::string utf8_path(std::filesystem::path const& path) {
    auto const value = path.u8string();
    return {reinterpret_cast<char const*>(value.data()), value.size()};
}

Bytes read_bytes(std::filesystem::path const& path, std::size_t const limit) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (input.fail()) {
        throw std::runtime_error("Could not open glTF source or a referenced local file: " + utf8_path(path));
    }
    auto const size = input.tellg();
    if (size < 0 || static_cast<std::uint64_t>(size) > limit) {
        throw std::runtime_error("A glTF file exceeds the importer payload limit.");
    }
    Bytes bytes(static_cast<std::size_t>(size));
    if (input.seekg(0).fail() || input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())).fail() ||
        input.peek() != std::char_traits<char>::eof() || input.bad()) {
        throw std::runtime_error("Could not read glTF source or a referenced local file.");
    }
    return bytes;
}

int hex_digit(char const digit) {
    constexpr std::string_view digits = "0123456789abcdef";
    auto const                 found = digits.find(digit >= 'A' && digit <= 'F' ? static_cast<char>(digit - 'A' + 'a') : digit);
    return found == std::string_view::npos ? -1 : static_cast<int>(found);
}

std::string decoded_json_string(char const* value) {
    if (value == nullptr) {
        return {};
    }
    std::u8string          result;
    std::string_view const source(value);
    result.reserve(source.size());
    for (std::size_t index = 0U; index < source.size(); ++index) {
        if (source[index] != '\\') {
            result.push_back(static_cast<char8_t>(source[index]));
            continue;
        }
        // cgltf preserves JSON escapes in strings. Windows paths also need paired surrogates decoded.
        if (++index >= source.size()) {
            throw std::runtime_error("A glTF JSON string ends in an escape.");
        }
        constexpr std::string_view   escapes = "\"\\/bfnrt";
        constexpr std::u8string_view replacements = u8"\"\\/\b\f\n\r\t";
        if (auto const escape = escapes.find(source[index]); escape != std::string_view::npos) {
            result.push_back(replacements[escape]);
            continue;
        }
        auto const read_code_unit = [&] {
            if (source[index] != 'u' || source.size() - index <= 4U) {
                throw std::runtime_error("A glTF JSON string contains an invalid escape.");
            }
            unsigned code_unit = 0U;
            for (unsigned hex = 0U; hex < 4U; ++hex) {
                int const digit = hex_digit(source[++index]);
                if (digit < 0) {
                    throw std::runtime_error("A glTF JSON string contains an invalid Unicode escape.");
                }
                code_unit = code_unit * 16U + static_cast<unsigned>(digit);
            }
            return code_unit;
        };
        unsigned code_point = read_code_unit();
        if (code_point >= 0xd800U && code_point <= 0xdbffU) {
            if (source.size() - index <= 2U || source[index + 1U] != '\\') {
                throw std::runtime_error("A glTF JSON string contains an unpaired surrogate.");
            }
            index += 2U;
            auto const tail = read_code_unit();
            if (tail < 0xdc00U || tail > 0xdfffU) {
                throw std::runtime_error("A glTF JSON string contains an unpaired surrogate.");
            }
            code_point = 0x10000U + ((code_point - 0xd800U) << 10) + tail - 0xdc00U;
        } else if (code_point >= 0xdc00U && code_point <= 0xdfffU) {
            throw std::runtime_error("A glTF JSON string contains an unpaired surrogate.");
        }
        if (code_point <= 0x7fU) {
            result.push_back(static_cast<char8_t>(code_point));
        } else {
            unsigned const tail_bytes = code_point <= 0x7ffU ? 1U : code_point <= 0xffffU ? 2U : 3U;
            unsigned const leading = tail_bytes == 1U ? 0xc0U : tail_bytes == 2U ? 0xe0U : 0xf0U;
            result.push_back(static_cast<char8_t>(leading | (code_point >> (tail_bytes * 6U))));
            for (unsigned tail = tail_bytes; tail > 0U; --tail) {
                result.push_back(static_cast<char8_t>(0x80U | ((code_point >> ((tail - 1U) * 6U)) & 0x3fU)));
            }
        }
    }
    return {reinterpret_cast<char const*>(result.data()), result.size()};
}

std::filesystem::path relative_uri_path(std::string_view const uri) {
    std::string decoded;
    decoded.reserve(uri.size());
    for (std::size_t index = 0U; index < uri.size(); ++index) {
        char character = uri[index];
        if (character == '%') {
            if (uri.size() - index < 3U) {
                throw std::runtime_error("A glTF URI has an incomplete escape.");
            }
            int const high = hex_digit(uri[index + 1U]);
            int const low = hex_digit(uri[index + 2U]);
            if (high < 0 || low < 0) {
                throw std::runtime_error("A glTF URI has an invalid escape.");
            }
            character = static_cast<char>(high * 16 + low);
            index += 2U;
        } else if (character == '?' || character == '#') {
            throw std::runtime_error("glTF external URI queries and fragments are unsupported.");
        }
        if (character == '\0' || character == ':') {
            throw std::runtime_error("A glTF external reference must be a local relative path.");
        }
        decoded.push_back(character);
    }
    auto const path = std::filesystem::path(std::u8string(decoded.begin(), decoded.end()));
    if (path.empty() || path.has_root_path()) {
        throw std::runtime_error("A glTF external reference must be a local relative path.");
    }
    return path;
}

Bytes decode_data_uri(std::string_view uri, std::size_t const limit) {
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    auto const                 comma = uri.find(',');
    if (comma == std::string_view::npos || !uri.substr(0U, comma).ends_with(";base64")) {
        throw std::runtime_error("Expected a base64 glTF data URI.");
    }
    auto       encoded = uri.substr(comma + 1U);
    auto const coded_size = encoded.size();
    if (auto const padding = encoded.find('='); padding != std::string_view::npos) {
        if (auto const suffix = encoded.substr(padding); coded_size % 4U != 0U || (suffix != "=" && suffix != "==")) {
            throw std::runtime_error("Malformed base64 padding in a glTF data URI.");
        }
        encoded = encoded.substr(0U, padding);
    }
    if (encoded.size() % 4U == 1U) {
        throw std::runtime_error("Malformed base64 length in a glTF data URI.");
    }
    auto const decoded_size = encoded.size() / 4U * 3U + encoded.size() % 4U * 3U / 4U;
    if (decoded_size > limit) {
        throw std::runtime_error("A glTF data URI exceeds the importer payload limit.");
    }
    Bytes decoded;
    decoded.reserve(decoded_size);
    unsigned bits = 0U;
    unsigned value = 0U;
    for (char const character : encoded) {
        auto const digit = alphabet.find(character);
        if (digit == std::string_view::npos) {
            throw std::runtime_error("Malformed base64 in a glTF data URI.");
        }
        value = (value << 6) | static_cast<unsigned>(digit);
        bits += 6U;
        if (bits >= 8U) {
            bits -= 8U;
            decoded.push_back(static_cast<std::uint8_t>(value >> bits));
        }
    }
    return decoded;
}

class SourcePayload {
public:
    explicit SourcePayload(std::filesystem::path directory, GltfSourceFile const& observe, ModelImportOptions options)
        : directory_(std::move(directory)), observe_(observe), options_(options) {}

    Bytes read(char const* value, bool image_dependency = false) {
        auto const uri = decoded_json_string(value);
        if (uri.starts_with("data:")) {
            auto bytes = decode_data_uri(uri, remaining_);
            remaining_ -= bytes.size();
            return bytes;
        }
        auto const path = relative_uri_path(uri);
        if (image_dependency && !std::filesystem::is_regular_file(directory_ / path)) {
            throw MissingTextureDependency("glTF image dependency is missing: " + utf8_path(path));
        }
        auto bytes = read_bytes(directory_ / path, remaining_);
        if (observe_) {
            auto const name = path.lexically_normal();
            observe_(name, bytes);
            static_cast<void>(observed_.insert(name));
        }
        remaining_ -= bytes.size();
        return bytes;
    }

    std::optional<Bytes> read_image(char const* value) {
        try {
            return read(value, true);
        } catch (MissingTextureDependency const& error) {
            if (!options_.allow_missing_textures) {
                throw;
            }
            auto message = std::string(error.what()) +
                           ". Imported without this texture; repair its native material binding or relink a complete source.";
            if (!std::ranges::contains(diagnostics_, message)) {
                diagnostics_.push_back(std::move(message));
            }
            return std::nullopt;
        }
    }

    std::vector<std::string> const& diagnostics() const { return diagnostics_; }

    Bytes copy(std::uint8_t const* data, std::size_t const size) {
        if (size > remaining_) {
            throw std::runtime_error("Embedded glTF images exceed the importer payload limit.");
        }
        remaining_ -= size;
        return {data, data + size};
    }

    void include_external(char const* value) {
        auto const uri = decoded_json_string(value);
        if (!observe_ || uri.empty() || uri.starts_with("data:")) {
            return;
        }
        if (auto const path = relative_uri_path(uri).lexically_normal(); !observed_.contains(path)) {
            static_cast<void>(read_image(value));
        }
    }

private:
    std::filesystem::path                     directory_;
    GltfSourceFile const&                     observe_;
    std::unordered_set<std::filesystem::path> observed_;
    std::size_t                               remaining_ = max_payload_bytes;
    ModelImportOptions                        options_;
    std::vector<std::string>                  diagnostics_;
};

void load_buffers(cgltf_data& data, SourcePayload& payload, std::vector<Bytes>& buffers) {
    buffers.resize(data.buffers_count);
    for (std::size_t index = 0U; index < data.buffers_count; ++index) {
        auto& buffer = data.buffers[index];
        if (buffer.size == 0U) {
            throw std::runtime_error("A glTF buffer has zero length.");
        }
        if (buffer.uri != nullptr) {
            buffers[index] = payload.read(buffer.uri);
            if (buffers[index].size() < buffer.size) {
                throw std::runtime_error("A glTF buffer is shorter than declared.");
            }
            buffer.data = buffers[index].data();
        } else if (gltf_compression_fallback(buffer)) {
            // Meshopt's virtual fallback buffer is populated per buffer view by the decoder.
            buffer.data = nullptr;
        } else if (index == 0U && data.bin != nullptr && data.bin_size >= buffer.size) {
            buffer.data = const_cast<void*>(data.bin);
        } else {
            throw std::runtime_error("A glTF buffer has no data.");
        }
    }
}

void check_span(cgltf_buffer_view const& view, std::size_t const offset, std::size_t const stride, std::size_t const count,
                std::size_t const element, std::size_t const component) {
    bool const aligned = component != 0U && offset % component == 0U && view.offset % component == 0U && stride % component == 0U;
    if (!aligned || count == 0U || offset > view.size || element > view.size - offset || stride < element ||
        count - 1U > (view.size - offset - element) / stride) {
        throw std::runtime_error("A glTF accessor is misaligned or exceeds its buffer view.");
    }
}

void check_accessors(cgltf_data const& data) {
    for (auto const& view : std::span(data.buffer_views, data.buffer_views_count)) {
        if (view.buffer == nullptr || view.offset > view.buffer->size || view.size > view.buffer->size - view.offset ||
            (view.data == nullptr && view.buffer->data == nullptr)) {
            throw std::runtime_error("A glTF buffer view exceeds its buffer.");
        }
    }
    for (auto const& accessor : std::span(data.accessors, data.accessors_count)) {
        auto const size = cgltf_calc_size(accessor.type, accessor.component_type);
        auto const component = cgltf_component_size(accessor.component_type);
        if (accessor.type == cgltf_type_invalid || size == 0U || component == 0U || accessor.count == 0U || accessor.count > max_indices ||
            (accessor.normalized != 0 && accessor.component_type == cgltf_component_type_r_32f)) {
            throw std::runtime_error("A glTF accessor has invalid element storage.");
        }
        if (accessor.buffer_view != nullptr) {
            check_span(*accessor.buffer_view, accessor.offset, accessor.stride, accessor.count, size, component);
        }
        if (accessor.is_sparse != 0) {
            auto const& sparse = accessor.sparse;
            auto const  index_size = cgltf_component_size(sparse.indices_component_type);
            if (sparse.indices_buffer_view == nullptr || sparse.values_buffer_view == nullptr || sparse.count > accessor.count) {
                throw std::runtime_error("Invalid glTF sparse accessor.");
            }
            check_span(*sparse.indices_buffer_view, sparse.indices_byte_offset, index_size, sparse.count, index_size, index_size);
            check_span(*sparse.values_buffer_view, sparse.values_byte_offset, size, sparse.count, size, component);
        }
    }
}

cgltf_accessor view_accessor(cgltf_buffer_view* view, cgltf_type type, cgltf_component_type component, bool const normalized,
                             std::size_t const offset, std::size_t const count) {
    cgltf_accessor result{};
    result.buffer_view = view;
    result.type = type;
    result.component_type = component;
    result.normalized = normalized ? 1 : 0;
    result.offset = offset;
    result.count = count;
    result.stride = cgltf_calc_size(type, component);
    return result;
}

std::vector<std::uint32_t> read_indices(cgltf_accessor const& accessor) {
    std::vector<std::uint32_t> indices(accessor.count);
    auto                       base = accessor;
    base.is_sparse = 0;
    if (base.buffer_view != nullptr &&
        cgltf_accessor_unpack_indices(&base, indices.data(), sizeof(std::uint32_t), indices.size()) != indices.size()) {
        throw std::runtime_error("Could not decode glTF indices.");
    }
    if (accessor.is_sparse != 0) {
        auto const& sparse = accessor.sparse;
        auto const  offset_accessor = view_accessor(sparse.indices_buffer_view, cgltf_type_scalar, sparse.indices_component_type, false,
                                                    sparse.indices_byte_offset, sparse.count);
        auto const  value_accessor = view_accessor(sparse.values_buffer_view, cgltf_type_scalar, accessor.component_type, false,
                                                   sparse.values_byte_offset, sparse.count);
        auto const  offsets = read_indices(offset_accessor);
        auto const  values = read_indices(value_accessor);
        for (std::size_t index = 0U; index < offsets.size(); ++index) {
            if (offsets[index] >= indices.size() || (index != 0U && offsets[index] <= offsets[index - 1U])) {
                throw std::runtime_error("Invalid glTF sparse accessor offsets.");
            }
            indices[offsets[index]] = values[index];
        }
    }
    return indices;
}

std::vector<float> read_attribute(cgltf_accessor const& accessor, cgltf_type type, std::size_t count) {
    if (accessor.type != type || accessor.count != count) {
        throw std::runtime_error("A glTF vertex attribute has an unexpected type or count.");
    }
    auto const         components = cgltf_num_components(type);
    std::vector<float> values(count * components);
    auto               base = accessor;
    base.is_sparse = 0;
    if (cgltf_accessor_unpack_floats(&base, values.data(), values.size()) != values.size()) {
        throw std::runtime_error("Could not decode a glTF vertex attribute.");
    }
    if (accessor.is_sparse != 0) {
        auto const& sparse = accessor.sparse;
        auto const  offset_accessor = view_accessor(sparse.indices_buffer_view, cgltf_type_scalar, sparse.indices_component_type, false,
                                                    sparse.indices_byte_offset, sparse.count);
        auto const  value_accessor = view_accessor(sparse.values_buffer_view, type, accessor.component_type, accessor.normalized != 0,
                                                   sparse.values_byte_offset, sparse.count);
        auto const  offsets = read_indices(offset_accessor);
        auto const  replacements = read_attribute(value_accessor, type, sparse.count);
        for (std::size_t index = 0U; index < offsets.size(); ++index) {
            if (offsets[index] >= count || (index != 0U && offsets[index] <= offsets[index - 1U])) {
                throw std::runtime_error("Invalid glTF sparse accessor offsets.");
            }
            static_cast<void>(
                std::copy_n(replacements.data() + index * components, components, values.data() + offsets[index] * components));
        }
    }
    if (!std::ranges::all_of(values, [](float const value) { return std::isfinite(value); })) {
        throw std::runtime_error("A glTF vertex attribute contains a nonfinite value.");
    }
    return values;
}

TextureAddress address_mode(cgltf_wrap_mode wrap) {
    switch (wrap) {
        case cgltf_wrap_mode_repeat:
            return TextureAddress::Repeat;
        case cgltf_wrap_mode_clamp_to_edge:
            return TextureAddress::Clamp;
        case cgltf_wrap_mode_mirrored_repeat:
            return TextureAddress::Mirror;
        default:
            throw std::runtime_error("A glTF sampler uses an invalid wrap mode.");
    }
}

class MaterialReader {
public:
    MaterialReader(cgltf_data const& data, SourcePayload& payload)
        : data_(data), payload_(payload), images_(data.images_count), missing_images_(data.images_count) {}

    [[nodiscard]] auto const& images() const { return images_; }

    SurfaceMaterial read(cgltf_material const* source) {
        SurfaceMaterial material;
        material.base_color = {1.0F, 1.0F, 1.0F};
        material.roughness = 1.0F;
        material.metallic = 1.0F;
        material.double_sided = false;
        if (source == nullptr) {
            return material;
        }
        auto const& pbr = source->pbr_metallic_roughness;
        material.base_color = {pbr.base_color_factor[0], pbr.base_color_factor[1], pbr.base_color_factor[2]};
        material.opacity = pbr.base_color_factor[3];
        material.roughness = pbr.roughness_factor;
        material.metallic = pbr.metallic_factor;
        material.double_sided = source->double_sided != 0;
        material.alpha_blend = source->alpha_mode == cgltf_alpha_mode_blend;
        material.alpha_cutoff = source->alpha_mode == cgltf_alpha_mode_mask ? source->alpha_cutoff : 0.0F;
        material.normal_scale = source->normal_texture.texture != nullptr ? source->normal_texture.scale : 1.0F;
        material.occlusion_strength = source->occlusion_texture.texture != nullptr ? source->occlusion_texture.scale : 1.0F;
        material.unlit = source->unlit != 0;
        float const strength = source->has_emissive_strength != 0 ? source->emissive_strength.emissive_strength : 1.0F;
        if (!std::isfinite(strength) || strength < 0.0F) {
            throw std::runtime_error("A glTF emissive strength must be finite and nonnegative.");
        }
        material.emission = {source->emissive_factor[0], source->emissive_factor[1], source->emissive_factor[2]};
        material.emission_strength = strength;

        std::array const unit_values{material.base_color.x, material.base_color.y, material.base_color.z,      material.opacity,
                                     material.roughness,    material.metallic,     material.occlusion_strength};
        if (std::array const emission{material.emission.x, material.emission.y, material.emission.z};
            !std::ranges::all_of(unit_values, [](float const x) { return x >= 0.0F && x <= 1.0F; }) ||
            !std::ranges::all_of(emission, [](float const x) { return std::isfinite(x) && x >= 0.0F; }) ||
            !std::isfinite(material.normal_scale) || !std::isfinite(material.alpha_cutoff) || material.alpha_cutoff < 0.0F) {
            throw std::runtime_error("A glTF material has an out-of-range factor.");
        }
        material.base_color_texture = texture(pbr.base_color_texture);
        material.metallic_roughness_texture = texture(pbr.metallic_roughness_texture);
        material.normal_texture = texture(source->normal_texture);
        material.occlusion_texture = texture(source->occlusion_texture);
        material.emissive_texture = texture(source->emissive_texture);
        read_optical_extensions(*source, material);
        if (source->has_pbr_specular_glossiness != 0) {
            auto const&      legacy = source->pbr_specular_glossiness;
            std::array const factors{legacy.diffuse_factor[0],  legacy.diffuse_factor[1],  legacy.diffuse_factor[2],
                                     legacy.diffuse_factor[3],  legacy.specular_factor[0], legacy.specular_factor[1],
                                     legacy.specular_factor[2], legacy.glossiness_factor};
            if (!std::ranges::all_of(factors, [](float value) { return value >= 0.0F && value <= 1.0F; })) {
                throw std::runtime_error("A glTF specular-glossiness factor must be between 0 and 1.");
            }
            material.specular_glossiness = true;
            material.base_color = {legacy.diffuse_factor[0], legacy.diffuse_factor[1], legacy.diffuse_factor[2]};
            material.opacity = legacy.diffuse_factor[3];
            material.specular_color = {legacy.specular_factor[0], legacy.specular_factor[1], legacy.specular_factor[2]};
            material.glossiness = legacy.glossiness_factor;
            material.roughness = 1.0F - legacy.glossiness_factor;
            material.metallic = 0.0F;
            material.base_color_texture = texture(legacy.diffuse_texture);
            material.specular_glossiness_texture = texture(legacy.specular_glossiness_texture);
            material.metallic_roughness_texture = {};
        }
        return material;
    }

private:
    TextureBinding json_texture(nlohmann::json const& extension, char const* name) {
        auto const found = extension.find(name);
        if (found == extension.end()) {
            return {};
        }
        if (!found->is_object() || !found->at("index").is_number_integer()) {
            throw std::runtime_error("A glTF extension texture requires an integer texture index.");
        }
        auto const index = found->at("index").get<std::int64_t>();
        if (index < 0 || static_cast<std::uint64_t>(index) >= data_.textures_count) {
            throw std::runtime_error("A glTF extension texture index is out of range.");
        }
        cgltf_texture_view view{};
        view.texture = data_.textures + index;
        if (found->contains("texCoord") && !found->at("texCoord").is_number_integer()) {
            throw std::runtime_error("A glTF texture coordinate set must be an integer.");
        }
        view.texcoord = found->value("texCoord", 0);
        view.scale = 1.F;
        if (auto const extensions = found->find("extensions"); extensions != found->end()) {
            if (!extensions->is_object()) {
                throw std::runtime_error("glTF texture extensions must be an object.");
            }
            if (auto const transform = extensions->find("KHR_texture_transform"); transform != extensions->end()) {
                if (!transform->is_object() ||
                    (transform->contains("offset") && (!transform->at("offset").is_array() || transform->at("offset").size() != 2U)) ||
                    (transform->contains("scale") && (!transform->at("scale").is_array() || transform->at("scale").size() != 2U)) ||
                    (transform->contains("texCoord") && !transform->at("texCoord").is_number_integer())) {
                    throw std::runtime_error("A glTF texture transform has an invalid value shape.");
                }
                auto const offset = transform->value("offset", std::array<float, 2U>{0, 0});
                auto const scale = transform->value("scale", std::array<float, 2U>{1, 1});
                view.has_transform = 1;
                std::ranges::copy(offset, view.transform.offset);
                std::ranges::copy(scale, view.transform.scale);
                view.transform.rotation = transform->value("rotation", 0.F);
                view.transform.has_texcoord = transform->contains("texCoord");
                view.transform.texcoord = transform->value("texCoord", 0);
            }
        }
        return texture(view);
    }

    void read_scatter_retroreflection(cgltf_material const& source, SurfaceMaterial& material) {
        for (auto const& extension : std::span(source.extensions, source.extensions_count)) {
            auto const name = decoded_json_string(extension.name);
            bool const scatter = name == "KHR_materials_scatter";
            if (!scatter && name != "KHR_materials_retroreflection") {
                continue;
            }
            if (source.unlit || source.has_pbr_specular_glossiness || (scatter && source.has_diffuse_transmission)) {
                throw std::runtime_error("glTF scattering and retroreflection require compatible lit metallic-roughness materials.");
            }
            auto const definition = nlohmann::json::parse(extension.data);
            if (!definition.is_object()) {
                throw std::runtime_error("A glTF material extension must be an object.");
            }
            if (scatter) {
                material.scatter = definition.value("scatterStrengthFactor", 0.F);
                material.scatter_anisotropy = definition.value("scatterAnisotropy", 0.F);
                if (definition.contains("multiscatterColorFactor") &&
                    (!definition.at("multiscatterColorFactor").is_array() || definition.at("multiscatterColorFactor").size() != 3U)) {
                    throw std::runtime_error("A glTF multiscatter color needs three channels.");
                }
                auto const color = definition.value("multiscatterColorFactor", std::array<float, 3U>{1, 1, 1});
                material.multiscatter_color = {color[0], color[1], color[2]};
                material.scatter_texture = json_texture(definition, "scatterStrengthTexture");
                material.multiscatter_color_texture = json_texture(definition, "multiscatterColorTexture");
            } else {
                material.retroreflection = definition.value("retroreflectionFactor", 0.F);
                material.retroreflection_texture = json_texture(definition, "retroreflectionTexture");
            }
        }
    }

    void read_optical_extensions(cgltf_material const& source, SurfaceMaterial& material) {
        auto const color = [](float const(&factor)[3]) { return XMFLOAT3{factor[0], factor[1], factor[2]}; };
        if (source.has_ior != 0) {
            material.index_of_refraction = source.ior.ior;
        }
        if (source.has_specular != 0) {
            auto const& specular = source.specular;
            material.specular_factor = specular.specular_factor;
            material.specular_color = color(specular.specular_color_factor);
            material.specular_texture = texture(specular.specular_texture);
            material.specular_color_texture = texture(specular.specular_color_texture);
        }
        if (source.has_clearcoat != 0) {
            auto const& coat = source.clearcoat;
            material.coat = coat.clearcoat_factor;
            material.coat_roughness = coat.clearcoat_roughness_factor;
            material.coat_normal_scale = coat.clearcoat_normal_texture.texture != nullptr ? coat.clearcoat_normal_texture.scale : 1.0F;
            material.coat_texture = texture(coat.clearcoat_texture);
            material.coat_roughness_texture = texture(coat.clearcoat_roughness_texture);
            material.coat_normal_texture = texture(coat.clearcoat_normal_texture);
        }
        if (source.has_sheen != 0) {
            material.sheen_color = color(source.sheen.sheen_color_factor);
            material.sheen_roughness = source.sheen.sheen_roughness_factor;
            material.sheen_color_texture = texture(source.sheen.sheen_color_texture);
            material.sheen_roughness_texture = texture(source.sheen.sheen_roughness_texture);
        }
        if (source.has_transmission != 0) {
            material.transmission = source.transmission.transmission_factor;
            material.transmission_texture = texture(source.transmission.transmission_texture);
        }
        if (source.has_volume != 0) {
            auto const& volume = source.volume;
            material.thickness_m = volume.thickness_factor;
            material.attenuation_color = color(volume.attenuation_color);
            if (!(volume.attenuation_distance > 0.0F) || !std::isfinite(volume.attenuation_distance)) {
                throw std::runtime_error("A glTF volume needs a positive attenuation distance.");
            }
            // cgltf represents the omitted (infinite) distance by FLT_MAX.
            material.attenuation_distance_m =
                volume.attenuation_distance == std::numeric_limits<float>::max() ? 0.0F : volume.attenuation_distance;
            material.thickness_texture = texture(volume.thickness_texture);
        }
        if (source.has_diffuse_transmission != 0) {
            auto const& diffuse = source.diffuse_transmission;
            material.diffuse_transmission = diffuse.diffuse_transmission_factor;
            material.diffuse_transmission_color = color(diffuse.diffuse_transmission_color_factor);
            material.diffuse_transmission_texture = texture(diffuse.diffuse_transmission_texture);
            material.diffuse_transmission_color_texture = texture(diffuse.diffuse_transmission_color_texture);
        }
        if (source.has_dispersion != 0) {
            material.dispersion = source.dispersion.dispersion;
        }
        if ((source.has_iridescence != 0 || source.has_anisotropy != 0) && (source.has_pbr_specular_glossiness != 0 || source.unlit != 0)) {
            throw std::runtime_error("glTF iridescence and anisotropy require a lit metallic-roughness material.");
        }
        if (source.has_iridescence != 0) {
            auto const& film = source.iridescence;
            material.iridescence = film.iridescence_factor;
            material.iridescence_ior = film.iridescence_ior;
            material.iridescence_thickness_min_nm = film.iridescence_thickness_min;
            material.iridescence_thickness_max_nm = film.iridescence_thickness_max;
            material.iridescence_texture = texture(film.iridescence_texture);
            material.iridescence_thickness_texture = texture(film.iridescence_thickness_texture);
        }
        if (source.has_anisotropy != 0) {
            material.anisotropy = source.anisotropy.anisotropy_strength;
            material.anisotropy_rotation = source.anisotropy.anisotropy_rotation;
            material.anisotropy_texture = texture(source.anisotropy.anisotropy_texture);
        }
        read_scatter_retroreflection(source, material);

        std::array const normalized{material.specular_factor,
                                    material.coat,
                                    material.coat_roughness,
                                    material.sheen_color.x,
                                    material.sheen_color.y,
                                    material.sheen_color.z,
                                    material.sheen_roughness,
                                    material.transmission,
                                    material.attenuation_color.x,
                                    material.attenuation_color.y,
                                    material.attenuation_color.z,
                                    material.diffuse_transmission,
                                    material.diffuse_transmission_color.x,
                                    material.diffuse_transmission_color.y,
                                    material.diffuse_transmission_color.z,
                                    material.iridescence,
                                    material.anisotropy,
                                    material.retroreflection,
                                    material.scatter,
                                    material.multiscatter_color.x,
                                    material.multiscatter_color.y,
                                    material.multiscatter_color.z};
        std::array const positive{material.specular_color.x,
                                  material.specular_color.y,
                                  material.specular_color.z,
                                  material.thickness_m,
                                  material.dispersion,
                                  material.iridescence_thickness_min_nm,
                                  material.iridescence_thickness_max_nm};
        if (float const ior = material.index_of_refraction;
            !std::ranges::all_of(normalized, [](float const x) { return x >= 0.0F && x <= 1.0F; }) ||
            !std::ranges::all_of(positive, [](float const x) { return std::isfinite(x) && x >= 0.0F; }) || !std::isfinite(ior) ||
            (ior != 0.0F && ior < 1.0F) || !std::isfinite(material.coat_normal_scale) || !std::isfinite(material.iridescence_ior) ||
            material.iridescence_ior < 1.0F || !std::isfinite(material.anisotropy_rotation) ||
            !(material.scatter_anisotropy > -1.F && material.scatter_anisotropy < 1.F)) {
            throw std::runtime_error("A glTF material extension has an out-of-range factor.");
        }
    }

    std::shared_ptr<ImageAsset const> image(cgltf_image const& source) {
        auto const index = cgltf_image_index(&data_, &source);
        auto&      entry = images_[index];
        if (missing_images_[index]) {
            return {};
        }
        if (entry == nullptr) {
            auto value = std::make_shared<ImageAsset>();
            if (source.uri != nullptr && source.buffer_view == nullptr) {
                auto encoded = payload_.read_image(source.uri);
                if (!encoded) {
                    missing_images_[index] = true;
                    return {};
                }
                value->encoded = std::move(*encoded);
            } else if (source.uri == nullptr && source.buffer_view != nullptr && source.buffer_view->size != 0U) {
                value->encoded = payload_.copy(cgltf_buffer_view_data(source.buffer_view), source.buffer_view->size);
            } else {
                throw std::runtime_error("A glTF image needs a URI or an embedded buffer view.");
            }
            constexpr std::array<std::uint8_t, 8U> png{0x89U, 0x50U, 0x4eU, 0x47U, 0x0dU, 0x0aU, 0x1aU, 0x0aU};
            constexpr std::array<std::uint8_t, 3U> jpeg{0xffU, 0xd8U, 0xffU};
            auto const                             is_png =
                value->encoded.size() >= png.size() && std::ranges::equal(png, value->encoded | std::views::take(png.size()));
            auto const is_jpeg =
                value->encoded.size() >= jpeg.size() && std::ranges::equal(jpeg, value->encoded | std::views::take(jpeg.size()));
            auto const is_ktx2 = platform::is_ktx2_image(value->encoded);
            auto const is_webp = platform::is_webp_image(value->encoded);
            if (std::string_view const mime = source.mime_type != nullptr ? source.mime_type : "";
                (!is_png && !is_jpeg && !is_ktx2 && !is_webp) ||
                (!mime.empty() && !((is_png && mime == "image/png") || (is_jpeg && mime == "image/jpeg") ||
                                    (is_ktx2 && mime == "image/ktx2") || (is_webp && mime == "image/webp")))) {
                throw std::runtime_error("A glTF image must contain PNG, JPEG, Basis KTX2, or WebP bytes matching its MIME type.");
            }
            entry = std::move(value);
        }
        return entry;
    }

    TextureBinding texture(cgltf_texture_view const& source) {
        if (source.texture == nullptr) {
            return {};
        }
        auto const texcoord = source.has_transform != 0 && source.transform.has_texcoord != 0 ? source.transform.texcoord : source.texcoord;
        auto const* source_image = source.texture->has_basisu != 0 ? source.texture->basisu_image
                                   : source.texture->has_webp != 0 ? source.texture->webp_image
                                                                   : source.texture->image;
        if (source_image == nullptr || texcoord < 0 || texcoord > 1) {
            throw std::runtime_error("glTF textures require a supported image and TEXCOORD_0 or TEXCOORD_1.");
        }
        TextureBinding binding{.image = image(*source_image), .texcoord = static_cast<unsigned>(texcoord)};
        if (source.has_transform != 0) {
            auto const& transform = source.transform;
            if (!std::ranges::all_of(transform.offset, [](float value) { return std::isfinite(value); }) ||
                !std::ranges::all_of(transform.scale, [](float value) { return std::isfinite(value); }) ||
                !std::isfinite(transform.rotation)) {
                throw std::runtime_error("A glTF texture transform contains nonfinite values.");
            }
            binding.transform = {.offset = {transform.offset[0], transform.offset[1]},
                                 .scale = {transform.scale[0], transform.scale[1]},
                                 .rotation = transform.rotation};
        }
        if (cgltf_sampler const* sampler = source.texture->sampler) {
            binding.address_u = address_mode(sampler->wrap_s);
            binding.address_v = address_mode(sampler->wrap_t);
            switch (sampler->mag_filter) {
                case cgltf_filter_type_undefined:
                case cgltf_filter_type_linear:
                    break;
                case cgltf_filter_type_nearest:
                    binding.sampling.magnification = TextureFilter::Nearest;
                    break;
                default:
                    throw std::runtime_error("A glTF magnification filter must be NEAREST or LINEAR.");
            }
            switch (sampler->min_filter) {
                case cgltf_filter_type_undefined:
                case cgltf_filter_type_linear_mipmap_linear:
                    break;
                case cgltf_filter_type_nearest:
                    binding.sampling.minification = TextureFilter::Nearest;
                    binding.sampling.mipmaps = TextureMipFilter::None;
                    break;
                case cgltf_filter_type_linear:
                    binding.sampling.mipmaps = TextureMipFilter::None;
                    break;
                case cgltf_filter_type_nearest_mipmap_nearest:
                    binding.sampling.minification = TextureFilter::Nearest;
                    binding.sampling.mipmaps = TextureMipFilter::Nearest;
                    break;
                case cgltf_filter_type_linear_mipmap_nearest:
                    binding.sampling.mipmaps = TextureMipFilter::Nearest;
                    break;
                case cgltf_filter_type_nearest_mipmap_linear:
                    binding.sampling.minification = TextureFilter::Nearest;
                    break;
                default:
                    throw std::runtime_error("The glTF minification filter is invalid.");
            }
        }
        return binding;
    }

    cgltf_data const&                              data_;
    SourcePayload&                                 payload_;
    std::vector<std::shared_ptr<ImageAsset const>> images_;
    std::vector<bool>                              missing_images_;
};

XMVECTOR normalized_or(XMVECTOR value, XMVECTOR fallback) {
    float const length_squared = XMVectorGetX(XMVector3LengthSq(value));
    return std::isfinite(length_squared) && length_squared > 1e-20F ? value / std::sqrt(length_squared) : fallback;
}

void generate_flat_normals(MeshAsset& mesh) {
    if (mesh.indices.size() > max_vertices) {
        throw std::runtime_error("Flat normals would exceed the glTF vertex limit.");
    }
    std::vector<MeshVertex> flat;
    flat.reserve(mesh.indices.size());
    for (std::size_t index = 0U; index < mesh.indices.size(); index += 3U) {
        auto       a = mesh.vertices[mesh.indices[index]];
        auto       b = mesh.vertices[mesh.indices[index + 1U]];
        auto       c = mesh.vertices[mesh.indices[index + 2U]];
        auto const origin = XMLoadFloat3(&a.position);
        auto const normal = normalized_or(XMVector3Cross(XMLoadFloat3(&b.position) - origin, XMLoadFloat3(&c.position) - origin),
                                          XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F));
        XMStoreFloat3(&a.normal, normal);
        b.normal = c.normal = a.normal;
        static_cast<void>(flat.insert(flat.end(), {a, b, c}));
    }
    remap_mesh_deformation(mesh, mesh.indices);
    mesh.vertices = std::move(flat);
    std::iota(mesh.indices.begin(), mesh.indices.end(), std::uint32_t{});
}

void generate_tangents(MeshAsset& mesh, bool has_texture_coordinates, unsigned texcoord) {
    struct TangentFrame {
        XMFLOAT3 tangent{};
        XMFLOAT3 bitangent{};
    };
    std::vector<TangentFrame> sums(has_texture_coordinates ? mesh.vertices.size() : 0U);
    if (has_texture_coordinates) {
        for (std::size_t index = 0U; index < mesh.indices.size(); index += 3U) {
            auto const  a = mesh.indices[index];
            auto const  b = mesh.indices[index + 1U];
            auto const  c = mesh.indices[index + 2U];
            auto const  va = mesh.vertices[a];
            auto const  vb = mesh.vertices[b];
            auto const  vc = mesh.vertices[c];
            auto const  uv_a = texcoord == 0U ? va.uv : va.uv1;
            auto const  uv_b = texcoord == 0U ? vb.uv : vb.uv1;
            auto const  uv_c = texcoord == 0U ? vc.uv : vc.uv1;
            float const u1 = uv_b.x - uv_a.x, u2 = uv_c.x - uv_a.x;
            float const v1 = uv_b.y - uv_a.y, v2 = uv_c.y - uv_a.y;
            float const determinant = u1 * v2 - u2 * v1;
            if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12F) {
                continue;
            }
            auto const edge_a = XMLoadFloat3(&vb.position) - XMLoadFloat3(&va.position);
            auto const edge_b = XMLoadFloat3(&vc.position) - XMLoadFloat3(&va.position);
            auto const tangent = (edge_a * v2 - edge_b * v1) / determinant;
            auto const bitangent = (edge_b * u1 - edge_a * u2) / determinant;
            for (auto const corner : {a, b, c}) {
                auto& sum = sums[corner];
                XMStoreFloat3(&sum.tangent, XMLoadFloat3(&sum.tangent) + tangent);
                XMStoreFloat3(&sum.bitangent, XMLoadFloat3(&sum.bitangent) + bitangent);
            }
        }
    }
    for (std::size_t index = 0U; index < mesh.vertices.size(); ++index) {
        auto&      vertex = mesh.vertices[index];
        auto const normal = XMLoadFloat3(&vertex.normal);
        auto const axis = std::abs(vertex.normal.x) < 0.8F ? XMVectorSet(1.0F, 0.0F, 0.0F, 0.0F) : XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F);
        auto const fallback = XMVector3Normalize(XMVector3Cross(axis, normal));
        auto       tangent = fallback;
        float      handedness = 1.0F;
        if (has_texture_coordinates) {
            auto const sum = XMLoadFloat3(&sums[index].tangent);
            auto const projected = sum - normal * XMVector3Dot(sum, normal);
            tangent = normalized_or(projected, fallback);
            auto const bitangent = XMLoadFloat3(&sums[index].bitangent);
            handedness = XMVectorGetX(XMVector3Dot(XMVector3Cross(normal, tangent), bitangent)) < 0.0F ? -1.0F : 1.0F;
        }
        XMStoreFloat4(&vertex.tangent, XMVectorSetW(tangent, handedness));
    }
}

bool quantized_component(cgltf_component_type const component) {
    return component == cgltf_component_type_r_8 || component == cgltf_component_type_r_8u || component == cgltf_component_type_r_16 ||
           component == cgltf_component_type_r_16u;
}

bool signed_normalized(cgltf_accessor const& accessor) {
    return accessor.normalized != 0 &&
           (accessor.component_type == cgltf_component_type_r_8 || accessor.component_type == cgltf_component_type_r_16);
}

void read_deformation(cgltf_primitive const& primitive, MeshAsset& mesh, bool const quantized, bool const decoded_geometry) {
    auto const       count = mesh.vertices.size();
    std::vector<int> joint_sets, weight_sets;
    for (auto const& attribute : std::span(primitive.attributes, primitive.attributes_count)) {
        if (attribute.type == cgltf_attribute_type_joints) {
            joint_sets.push_back(attribute.index);
        }
        if (attribute.type == cgltf_attribute_type_weights) {
            weight_sets.push_back(attribute.index);
        }
    }
    std::ranges::sort(joint_sets);
    std::ranges::sort(weight_sets);
    if (joint_sets != weight_sets || (!joint_sets.empty() && joint_sets.front() < 0) ||
        std::adjacent_find(joint_sets.begin(), joint_sets.end()) != joint_sets.end()) {
        throw std::runtime_error("glTF skin attributes need matching, distinct JOINTS_n and WEIGHTS_n sets.");
    }
    if (!joint_sets.empty()) {
        if (joint_sets.size() > max_payload_bytes / (count * 4U * sizeof(MeshSkinInfluence))) {
            throw std::runtime_error("glTF skin influences exceed the geometry budget.");
        }
        struct Set {
            std::vector<float> joints, weights;
        };
        std::vector<Set> sets;
        for (auto const index : joint_sets) {
            auto const& joints = *cgltf_find_accessor(&primitive, cgltf_attribute_type_joints, index);
            auto const& weights = *cgltf_find_accessor(&primitive, cgltf_attribute_type_weights, index);
            if (joints.normalized != 0 ||
                (joints.component_type != cgltf_component_type_r_8u && joints.component_type != cgltf_component_type_r_16u &&
                 !(decoded_geometry && joints.component_type == cgltf_component_type_r_32f)) ||
                (weights.component_type != cgltf_component_type_r_32f &&
                 !(weights.normalized != 0 &&
                   (weights.component_type == cgltf_component_type_r_8u || weights.component_type == cgltf_component_type_r_16u)))) {
                throw std::runtime_error(
                    "glTF joints require unsigned indices and weights require FLOAT or normalized unsigned components.");
            }
            sets.push_back({read_attribute(joints, cgltf_type_vec4, count), read_attribute(weights, cgltf_type_vec4, count)});
        }
        mesh.skin_vertices.reserve(count);
        for (std::size_t vertex = 0; vertex < count; ++vertex) {
            auto const first = mesh.skin_influences.size();
            double     sum = 0;
            for (auto const& set : sets) {
                for (std::size_t component = 0; component < 4U; ++component) {
                    auto const joint = set.joints[vertex * 4U + component];
                    auto const weight = set.weights[vertex * 4U + component];
                    if (joint < 0 || joint > 65535 || std::floor(joint) != joint || weight < 0 || weight > 1) {
                        throw std::runtime_error("A glTF skin index or weight is outside its representable range.");
                    }
                    if (weight != 0) {
                        mesh.skin_influences.push_back({static_cast<std::uint32_t>(joint), weight});
                        sum += weight;
                    }
                }
            }
            if (!std::isfinite(sum) || sum <= 0) {
                throw std::runtime_error("A glTF skinned vertex has no positive influence.");
            }
            auto const influences = mesh.skin_influences.size() - first;
            for (std::size_t offset = 0; offset < influences; ++offset) {
                mesh.skin_influences[first + offset].weight = static_cast<float>(mesh.skin_influences[first + offset].weight / sum);
            }
            mesh.skin_vertices.push_back({static_cast<std::uint32_t>(first), static_cast<std::uint32_t>(influences)});
        }
    }
    if (primitive.targets_count > max_payload_bytes / (std::max<std::size_t>(1U, count) * sizeof(XMFLOAT3) * 3U)) {
        throw std::runtime_error("glTF morph targets exceed the geometry budget.");
    }
    mesh.morph_targets.resize(primitive.targets_count);
    for (std::size_t index = 0; index < primitive.targets_count; ++index) {
        auto& target = mesh.morph_targets[index];
        target.name = "Target " + std::to_string(index + 1U);
        for (auto const& attribute : std::span(primitive.targets[index].attributes, primitive.targets[index].attributes_count)) {
            auto* stream = attribute.type == cgltf_attribute_type_position  ? &target.positions
                           : attribute.type == cgltf_attribute_type_normal  ? &target.normals
                           : attribute.type == cgltf_attribute_type_tangent ? &target.tangents
                                                                            : nullptr;
            if (!stream) {
                throw std::runtime_error("A glTF morph target contains an unsupported attribute semantic.");
            }
            auto const& accessor = *attribute.data;
            if (!stream->empty() || !cgltf_find_accessor(&primitive, attribute.type, attribute.index) ||
                (accessor.component_type != cgltf_component_type_r_32f && !(quantized && quantized_component(accessor.component_type)))) {
                throw std::runtime_error("A morph target requires a matching base attribute and supported component type.");
            }
            auto const values = read_attribute(accessor, cgltf_type_vec3, count);
            stream->reserve(count);
            for (std::size_t vertex = 0; vertex < count; ++vertex) {
                stream->push_back({values[vertex * 3U], values[vertex * 3U + 1U], -values[vertex * 3U + 2U]});
            }
        }
    }
    mesh.recompute_deformed_normals = mesh.topology == MeshTopology::Triangles &&
                                      (!mesh.morph_targets.empty() || !mesh.skin_vertices.empty()) &&
                                      !cgltf_find_accessor(&primitive, cgltf_attribute_type_normal, 0);
    validate_mesh_deformation(mesh);
}

std::shared_ptr<MeshAsset> read_mesh(cgltf_primitive const& primitive, SurfaceMaterial const& material, bool const quantized,
                                     bool const decoded_geometry = false) {
    if (primitive.has_draco_mesh_compression != 0) {
        DecodedGltfPrimitive const decoded(primitive, max_payload_bytes);
        return read_mesh(decoded.get(), material, quantized, true);
    }
    bool const triangles = primitive.type == cgltf_primitive_type_triangles || primitive.type == cgltf_primitive_type_triangle_strip ||
                           primitive.type == cgltf_primitive_type_triangle_fan;
    bool const lines = primitive.type == cgltf_primitive_type_lines || primitive.type == cgltf_primitive_type_line_strip ||
                       primitive.type == cgltf_primitive_type_line_loop;
    if (!triangles && !lines && primitive.type != cgltf_primitive_type_points) {
        throw std::runtime_error("The glTF primitive has an invalid topology mode.");
    }
    auto const* colors = cgltf_find_accessor(&primitive, cgltf_attribute_type_color, 0);
    auto const* positions = cgltf_find_accessor(&primitive, cgltf_attribute_type_position, 0);
    auto const* normals = cgltf_find_accessor(&primitive, cgltf_attribute_type_normal, 0);
    auto const* tangents = cgltf_find_accessor(&primitive, cgltf_attribute_type_tangent, 0);
    auto const* uv0 = cgltf_find_accessor(&primitive, cgltf_attribute_type_texcoord, 0);
    auto const* uv1 = cgltf_find_accessor(&primitive, cgltf_attribute_type_texcoord, 1);
    if (positions == nullptr || positions->count > max_vertices ||
        (positions->component_type != cgltf_component_type_r_32f && !(quantized && quantized_component(positions->component_type)))) {
        throw std::runtime_error("A glTF POSITION accessor needs FLOAT or a declared KHR_mesh_quantization integer type.");
    }
    auto const vertex_count = positions->count;
    auto       mesh = std::make_shared<MeshAsset>();
    mesh->topology = triangles ? MeshTopology::Triangles : lines ? MeshTopology::Lines : MeshTopology::Points;
    mesh->shading = triangles || (normals && tangents) ? MeshShading::Surface
                    : normals                          ? MeshShading::SurfaceWithoutNormalMaps
                                                       : MeshShading::Unlit;
    mesh->texcoord_mask = static_cast<std::uint8_t>((uv0 != nullptr ? 1U : 0U) | (uv1 != nullptr ? 2U : 0U));
    mesh->vertices.resize(vertex_count);
    for (auto const* binding :
         {&material.base_color_texture, &material.metallic_roughness_texture, &material.normal_texture, &material.occlusion_texture,
          &material.emissive_texture, &material.specular_texture, &material.specular_color_texture, &material.coat_texture,
          &material.coat_roughness_texture, &material.coat_normal_texture, &material.sheen_color_texture, &material.sheen_roughness_texture,
          &material.transmission_texture, &material.thickness_texture, &material.diffuse_transmission_texture,
          &material.diffuse_transmission_color_texture}) {
        if (mesh->shading != MeshShading::Surface && (binding == &material.normal_texture || binding == &material.coat_normal_texture)) {
            continue;
        }
        if (binding->image && (binding->texcoord == 0U ? uv0 : uv1) == nullptr) {
            throw std::runtime_error("A textured glTF primitive is missing its requested UV set.");
        }
    }
    if (auto const index_count = primitive.indices != nullptr ? primitive.indices->count : vertex_count;
        index_count < vertices_per_primitive(mesh->topology) ||
        (primitive.type == cgltf_primitive_type_triangles && index_count % 3U != 0U) ||
        (primitive.type == cgltf_primitive_type_lines && index_count % 2U != 0U) || index_count > max_indices) {
        throw std::runtime_error("A glTF primitive needs a nonempty index stream containing complete primitives of its topology.");
    }
    if (primitive.indices != nullptr) {
        auto const component = primitive.indices->component_type;
        if (primitive.indices->normalized != 0 || primitive.indices->type != cgltf_type_scalar ||
            (component != cgltf_component_type_r_8u && component != cgltf_component_type_r_16u &&
             component != cgltf_component_type_r_32u)) {
            throw std::runtime_error("A glTF index accessor needs unnormalized unsigned scalar components.");
        }
        mesh->indices = read_indices(*primitive.indices);
    } else {
        mesh->indices.resize(vertex_count);
        std::iota(mesh->indices.begin(), mesh->indices.end(), std::uint32_t{});
    }
    if (std::ranges::any_of(mesh->indices, [vertex_count](std::uint32_t const index) { return index >= vertex_count; })) {
        throw std::runtime_error("A glTF primitive index is out of range.");
    }
    if (triangles && primitive.type != cgltf_primitive_type_triangles) {
        auto const triangle_count = mesh->indices.size() - 2U;
        if (triangle_count > max_indices / 3U) {
            throw std::runtime_error("Triangulating a glTF primitive would exceed the index limit.");
        }
        auto const source = std::move(mesh->indices);
        mesh->indices.resize(triangle_count * 3U);
        for (std::size_t triangle = 0U; triangle < triangle_count; ++triangle) {
            bool const strip = primitive.type == cgltf_primitive_type_triangle_strip;
            mesh->indices[triangle * 3U] = strip ? source[triangle] : source[0];
            mesh->indices[triangle * 3U + 1U] = source[triangle + 1U];
            mesh->indices[triangle * 3U + 2U] = source[triangle + 2U];
            if (strip && (triangle & 1U) != 0U) {
                std::swap(mesh->indices[triangle * 3U], mesh->indices[triangle * 3U + 1U]);
            }
        }
    } else if (lines && primitive.type != cgltf_primitive_type_lines) {
        bool const loop = primitive.type == cgltf_primitive_type_line_loop;
        auto const segment_count = mesh->indices.size() - (loop ? 0U : 1U);
        if (segment_count > max_indices / 2U)
            throw std::runtime_error("A glTF line primitive exceeds the native index limit.");
        auto const source = std::move(mesh->indices);
        mesh->indices.resize(segment_count * 2U);
        for (std::size_t segment = 0; segment < segment_count; ++segment) {
            mesh->indices[segment * 2U] = source[segment];
            mesh->indices[segment * 2U + 1U] = source[(segment + 1U) % source.size()];
        }
    }
    if (triangles) {
        for (std::size_t index = 0U; index < mesh->indices.size(); index += 3U) {
            std::swap(mesh->indices[index + 1U], mesh->indices[index + 2U]);
        }
    }

    {
        auto const      values = read_attribute(*positions, cgltf_type_vec3, vertex_count);
        constexpr float infinity = std::numeric_limits<float>::infinity();
        auto            minimum = XMVectorReplicate(infinity);
        auto            maximum = XMVectorReplicate(-infinity);
        for (std::size_t index = 0U; index < vertex_count; ++index) {
            mesh->vertices[index].position = {values[index * 3U], values[index * 3U + 1U], -values[index * 3U + 2U]};
            auto const point = XMLoadFloat3(&mesh->vertices[index].position);
            minimum = XMVectorMin(minimum, point);
            maximum = XMVectorMax(maximum, point);
        }
        XMStoreFloat3(&mesh->min, minimum);
        XMStoreFloat3(&mesh->max, maximum);
    }
    if (colors != nullptr) {
        auto const component = colors->component_type;
        if ((colors->type != cgltf_type_vec3 && colors->type != cgltf_type_vec4) ||
            (component != cgltf_component_type_r_32f &&
             !(colors->normalized != 0 && (component == cgltf_component_type_r_8u || component == cgltf_component_type_r_16u)))) {
            throw std::runtime_error("glTF COLOR_0 needs VEC3/VEC4 FLOAT or normalized unsigned byte/short components.");
        }
        auto const values = read_attribute(*colors, colors->type, vertex_count);
        auto const components = cgltf_num_components(colors->type);
        if (std::ranges::any_of(values, [](float value) { return value < 0.0F || value > 1.0F; })) {
            throw std::runtime_error("glTF vertex colors must be between zero and one.");
        }
        for (std::size_t index = 0U; index < vertex_count; ++index) {
            auto const offset = index * components;
            mesh->vertices[index].color = {values[offset], values[offset + 1U], values[offset + 2U],
                                           components == 4U ? values[offset + 3U] : 1.0F};
        }
    }
    if (normals != nullptr) {
        if (normals->component_type != cgltf_component_type_r_32f && !(quantized && signed_normalized(*normals))) {
            throw std::runtime_error("A glTF NORMAL accessor needs FLOAT or declared normalized signed quantized components.");
        }
        auto const values = read_attribute(*normals, cgltf_type_vec3, vertex_count);
        for (std::size_t index = 0U; index < vertex_count; ++index) {
            auto const normal = XMVectorSet(values[index * 3U], values[index * 3U + 1U], -values[index * 3U + 2U], 0.0F);
            XMStoreFloat3(&mesh->vertices[index].normal, normalized_or(normal, XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F)));
        }
    }
    for (auto const [source, member] : {std::pair{uv0, &MeshVertex::uv}, std::pair{uv1, &MeshVertex::uv1}}) {
        if (source == nullptr) {
            continue;
        }
        if (auto const component = source->component_type;
            component != cgltf_component_type_r_32f &&
            !(source->normalized != 0 && (component == cgltf_component_type_r_8u || component == cgltf_component_type_r_16u)) &&
            !(quantized && quantized_component(component))) {
            throw std::runtime_error("A glTF UV accessor must use float or normalized unsigned components.");
        }
        auto const values = read_attribute(*source, cgltf_type_vec2, vertex_count);
        for (std::size_t index = 0U; index < vertex_count; ++index) {
            mesh->vertices[index].*member = {values[index * 2U], values[index * 2U + 1U]};
        }
    }
    mesh->tangent_texcoord = material.normal_texture.image
                                 ? material.normal_texture.texcoord
                                 : (uv0 != nullptr || uv1 == nullptr || (normals != nullptr && tangents != nullptr) ? 0U : 1U);
    read_deformation(primitive, *mesh, quantized, decoded_geometry);
    if (normals != nullptr && tangents != nullptr) {
        if (tangents->component_type != cgltf_component_type_r_32f && !(quantized && signed_normalized(*tangents))) {
            throw std::runtime_error("A glTF TANGENT accessor needs FLOAT or declared normalized signed quantized components.");
        }
        auto const values = read_attribute(*tangents, cgltf_type_vec4, vertex_count);
        for (std::size_t index = 0U; index < vertex_count; ++index) {
            float const sign = values[index * 4U + 3U];
            if (std::abs(sign) != 1.0F) {
                throw std::runtime_error("A glTF tangent handedness must be -1 or 1.");
            }
            mesh->vertices[index].tangent = {values[index * 4U], values[index * 4U + 1U], -values[index * 4U + 2U], -sign};
        }
    } else {
        if (normals == nullptr && triangles) {
            generate_flat_normals(*mesh);
        } else if (normals == nullptr) {
            for (auto& vertex : mesh->vertices)
                vertex.normal = {0, 1, 0};
        }
        auto const channel = mesh->tangent_texcoord;
        generate_tangents(*mesh, triangles && (channel == 0U ? uv0 : uv1) != nullptr, channel);
    }
    return mesh;
}

char const* parse_error(cgltf_result result) {
    switch (result) {
        case cgltf_result_data_too_short:
            return "The glTF data is incomplete.";
        case cgltf_result_unknown_format:
            return "Expected glTF 2.0 or GLB.";
        case cgltf_result_invalid_json:
            return "The glTF JSON is invalid.";
        case cgltf_result_out_of_memory:
            return "Not enough memory to parse glTF.";
        case cgltf_result_legacy_gltf:
            return "glTF 1.x is unsupported.";
        default:
            return "The glTF document is invalid.";
    }
}

bool finite_affine(XMFLOAT4X4 const& matrix) {
    for (auto const& row : matrix.m) {
        if (!std::ranges::all_of(row, [](float const value) { return std::isfinite(value); })) {
            return false;
        }
    }
    return matrix._14 == 0.0F && matrix._24 == 0.0F && matrix._34 == 0.0F && matrix._44 == 1.0F;
}

struct SourceIdentity {
    std::string name, key;
};

template <class Entry> std::vector<SourceIdentity> identify_sources(std::span<Entry const> source, std::string_view const label) {
    std::vector<SourceIdentity>                  result;
    std::unordered_map<std::string, std::size_t> counts;
    result.reserve(source.size());
    for (auto const& entry : source) {
        auto name = decoded_json_string(entry.name);
        if (std::ranges::any_of(name, [](unsigned char const c) { return c < 32U; })) {
            name.clear();
        }
        if (!name.empty()) {
            ++counts[name];
        }
        result.push_back({.name = std::move(name), .key = {}});
    }
    for (std::size_t i = 0U; i < result.size(); ++i) {
        auto& [name, key] = result[i];
        key = !name.empty() && counts.at(name) == 1U ? "name:" + name : "index:" + std::to_string(i);
        if (name.empty() && !label.empty()) {
            name = std::string(label) + " " + std::to_string(i + 1U);
        }
    }
    return result;
}

bool has_extension(cgltf_data const& data, std::string_view const name) {
    return std::ranges::any_of(std::span(data.extensions_used, data.extensions_used_count),
                               [name](char const* extension) { return decoded_json_string(extension) == name; });
}

bool node_visible(cgltf_node const& node) {
    for (auto const& extension : std::span(node.extensions, node.extensions_count)) {
        if (decoded_json_string(extension.name) == "KHR_node_visibility") {
            auto const value = nlohmann::json::parse(extension.data);
            if (!value.is_object() || (value.contains("visible") && !value.at("visible").is_boolean())) {
                throw std::runtime_error("KHR_node_visibility.visible must be a boolean.");
            }
            return value.value("visible", true);
        }
    }
    return true;
}

std::optional<nlohmann::json> source_extension(std::span<cgltf_extension const> extensions, std::string_view name) {
    for (auto const& extension : extensions) {
        if (decoded_json_string(extension.name) == name) {
            return nlohmann::json::parse(extension.data);
        }
    }
    return {};
}

void read_image_based_environment(cgltf_data const& data, SourcePayload& payload, GltfAsset& result) {
    constexpr std::string_view name = "EXT_lights_image_based";
    auto const*                scene = data.scene ? data.scene : data.scenes_count != 0 ? data.scenes : nullptr;
    if (!scene) {
        return;
    }
    auto const reference = source_extension(std::span(scene->extensions, scene->extensions_count), name);
    if (!reference) {
        return;
    }
    auto const definition = source_extension(std::span(data.data_extensions, data.data_extensions_count), name);
    if (!definition || !reference->is_object() || !reference->contains("light") || !reference->at("light").is_number_unsigned() ||
        !definition->contains("lights") || !definition->at("lights").is_array()) {
        throw std::runtime_error("EXT_lights_image_based needs a scene light index and a root lights array.");
    }
    auto const index = reference->at("light").get<std::size_t>();
    if (index >= definition->at("lights").size()) {
        throw std::runtime_error("The glTF scene references a missing image-based light.");
    }
    auto const& source = definition->at("lights")[index];
    auto        environment = std::make_shared<ImageBasedEnvironment>();
    if (!source.at("specularImageSize").is_number_unsigned()) {
        throw std::runtime_error("An environment face size must be an unsigned integer.");
    }
    auto const size = source.at("specularImageSize").get<std::uint64_t>();
    if (size == 0 || size > 4096U || !std::has_single_bit(size)) {
        throw std::runtime_error("An image-based light needs valid power-of-two faces.");
    }
    environment->source_face_size = static_cast<unsigned>(size);
    auto const& coefficient_values = source.at("irradianceCoefficients");
    if (!coefficient_values.is_array() || coefficient_values.size() != 9 ||
        std::ranges::any_of(coefficient_values, [](auto const& row) { return !row.is_array() || row.size() != 3; })) {
        throw std::runtime_error("Image-based irradiance needs exactly nine RGB coefficients.");
    }
    auto const coefficients = coefficient_values.get<std::array<std::array<float, 3>, 9>>();
    for (std::size_t coefficient = 0; coefficient < coefficients.size(); ++coefficient) {
        environment->irradiance[coefficient] = {coefficients[coefficient][0], coefficients[coefficient][1], coefficients[coefficient][2]};
    }
    auto const& mips = source.at("specularImages");
    if (!mips.is_array() || mips.empty() || mips.size() > static_cast<std::size_t>(std::bit_width(size))) {
        throw std::runtime_error("An image-based light needs a nonempty valid roughness mip chain.");
    }
    for (std::size_t mip = 0; mip < mips.size(); ++mip) {
        if (!mips[mip].is_array() || mips[mip].size() != 6 ||
            std::ranges::any_of(mips[mip], [](auto const& face) { return !face.is_number_unsigned(); })) {
            throw std::runtime_error("Every environment roughness level needs six unsigned image indices.");
        }
        auto const                       indices = mips[mip].get<std::array<std::uint64_t, 6>>();
        std::array<core::LinearImage, 6> faces;
        for (std::size_t face = 0; face < indices.size(); ++face) {
            if (indices[face] >= data.images_count) {
                throw std::runtime_error("An environment cube face references a missing image.");
            }
            auto const& image = data.images[indices[face]];
            Bytes       encoded;
            if (image.uri && !image.buffer_view) {
                encoded = payload.read(image.uri);
            } else if (!image.uri && image.buffer_view && image.buffer_view->size != 0) {
                encoded = payload.copy(cgltf_buffer_view_data(image.buffer_view), image.buffer_view->size);
            } else {
                throw std::runtime_error("An environment image needs a URI or an embedded buffer view.");
            }
            constexpr std::array<std::uint8_t, 8> png{137, 80, 78, 71, 13, 10, 26, 10};
            bool const                            is_png = encoded.size() >= 26U && std::ranges::equal(png, encoded | std::views::take(8));
            bool const is_jpeg = encoded.size() >= 3U && encoded[0] == 255 && encoded[1] == 216 && encoded[2] == 255;
            if ((!is_png && !is_jpeg) ||
                (image.mime_type && decoded_json_string(image.mime_type) != (is_png ? "image/png" : "image/jpeg"))) {
                throw std::runtime_error("EXT_lights_image_based faces must be PNG or JPEG images matching their MIME type.");
            }
            bool const rgbd = is_png && encoded[25] == 6;
            auto const decoded = platform::decode_texture_unorm(encoded);
            auto const face_size = static_cast<unsigned>(size >> mip);
            if (decoded.width != face_size || decoded.height != face_size) {
                throw std::runtime_error("An environment cube face does not match its declared mip dimensions.");
            }
            faces[face] = decode_environment_pixels(decoded, rgbd);
        }
        environment->radiance_mips.push_back(environment_cube_to_latlong(faces));
    }
    validate_image_based_environment(*environment);
    if (source.contains("rotation") && (!source.at("rotation").is_array() || source.at("rotation").size() != 4)) {
        throw std::runtime_error("An image-based light rotation must contain four quaternion components.");
    }
    float const    strength = source.value("intensity", 1.F);
    auto const     rotation = source.value("rotation", std::array<float, 4>{0, 0, 0, 1});
    XMFLOAT4 const quaternion{-rotation[0], -rotation[1], rotation[2], rotation[3]};
    auto const     q = XMLoadFloat4(&quaternion);
    float const    length = XMVectorGetX(XMVector4Length(q));
    if (!std::isfinite(strength) || strength < 0 || !std::isfinite(length) || length == 0) {
        throw std::runtime_error("An image-based light needs finite intensity and a nonzero quaternion.");
    }
    ModelEnvironmentSource imported{
        .name = source.value("name", std::string("Environment")),
        .key = "index:" + std::to_string(index),
        .image = std::make_shared<ImageAsset const>(ImageAsset{platform::encode_radiance_hdr(environment->radiance_mips[0])}),
        .strength = strength,
        .image_based = environment};
    XMStoreFloat4x4(&imported.transform, XMMatrixRotationQuaternion(q / length));
    result.nodes.push_back({.name = imported.name,
                            .parent = {},
                            .mesh = {},
                            .transform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1},
                            .environment = result.environments.size()});
    result.environments.push_back(std::move(imported));
}

void read_cameras_lights(cgltf_data const& data, GltfAsset& result) {
    auto const cameras = identify_sources(std::span<cgltf_camera const>(data.cameras, data.cameras_count), "Camera");
    result.cameras.reserve(data.cameras_count);
    for (std::size_t index = 0U; index < data.cameras_count; ++index) {
        auto const&       source = data.cameras[index];
        ModelCameraSource camera{.name = cameras[index].name, .key = cameras[index].key};
        if (source.type == cgltf_camera_type_perspective) {
            auto const& perspective = source.data.perspective;
            camera.vertical_fov_radians = perspective.yfov;
            camera.near_distance_m = perspective.znear;
            if (perspective.has_zfar != 0) {
                camera.far_distance_m = perspective.zfar;
            }
            if (perspective.has_aspect_ratio != 0) {
                camera.aspect_ratio = perspective.aspect_ratio;
            }
            if (!std::isfinite(camera.vertical_fov_radians) || camera.vertical_fov_radians <= 0.0F ||
                camera.vertical_fov_radians >= XM_PI || camera.near_distance_m <= 0.0F ||
                (camera.aspect_ratio && (!std::isfinite(*camera.aspect_ratio) || *camera.aspect_ratio <= 0.0F))) {
                throw std::runtime_error("A glTF perspective camera has invalid optics.");
            }
        } else if (source.type == cgltf_camera_type_orthographic) {
            auto const& orthographic = source.data.orthographic;
            camera.projection = ModelCameraSource::Projection::Orthographic;
            camera.near_distance_m = orthographic.znear;
            camera.far_distance_m = orthographic.zfar;
            camera.orthographic_magnification = {orthographic.xmag, orthographic.ymag};
            if (!std::isfinite(orthographic.xmag) || !std::isfinite(orthographic.ymag) || orthographic.xmag <= 0.0F ||
                orthographic.ymag <= 0.0F || camera.near_distance_m < 0.0F) {
                throw std::runtime_error("A glTF orthographic camera has invalid magnification or near distance.");
            }
        } else {
            throw std::runtime_error("A glTF camera has an invalid projection type.");
        }
        if (!std::isfinite(camera.near_distance_m) ||
            (camera.far_distance_m && (!std::isfinite(*camera.far_distance_m) || *camera.far_distance_m <= camera.near_distance_m))) {
            throw std::runtime_error("A glTF camera has invalid clipping distances.");
        }
        result.cameras.push_back(std::move(camera));
    }

    auto const lights = identify_sources(std::span<cgltf_light const>(data.lights, data.lights_count), "Light");
    result.lights.reserve(data.lights_count);
    for (std::size_t index = 0U; index < data.lights_count; ++index) {
        auto const&      source = data.lights[index];
        ModelLightSource light{.name = lights[index].name, .key = lights[index].key};
        switch (source.type) {
            case cgltf_light_type_point:
                light.kind = ModelLightSource::Kind::Point;
                break;
            case cgltf_light_type_spot:
                light.kind = ModelLightSource::Kind::Spot;
                break;
            case cgltf_light_type_directional:
                light.kind = ModelLightSource::Kind::Directional;
                break;
            default:
                throw std::runtime_error("A glTF punctual light has an invalid type.");
        }
        light.color = {source.color[0], source.color[1], source.color[2]};
        light.intensity = source.intensity;
        if (!std::ranges::all_of(source.color, [](float const value) { return std::isfinite(value) && value >= 0.0F && value <= 1.0F; }) ||
            !std::isfinite(source.intensity) || source.intensity < 0.0F || !std::isfinite(source.range) || source.range < 0.0F) {
            throw std::runtime_error("A glTF punctual light has invalid photometric properties.");
        }
        if (source.range > 0.0F) {
            light.range_m = source.range;
        }
        if (source.type == cgltf_light_type_spot) {
            light.inner_cone_radians = source.spot_inner_cone_angle;
            light.outer_cone_radians = source.spot_outer_cone_angle;
            if (!std::isfinite(light.inner_cone_radians) || !std::isfinite(light.outer_cone_radians) || light.inner_cone_radians < 0.0F ||
                light.inner_cone_radians >= light.outer_cone_radians || light.outer_cone_radians > XM_PIDIV2) {
                throw std::runtime_error("A glTF spot light has invalid cone angles.");
            }
        }
        result.lights.push_back(std::move(light));
    }
}

std::vector<XMFLOAT4X4> read_instance_transforms(cgltf_node const& node) {
    if (node.has_mesh_gpu_instancing == 0) {
        return {};
    }
    auto const attributes = std::span(node.mesh_gpu_instancing.attributes, node.mesh_gpu_instancing.attributes_count);
    if (node.mesh == nullptr || attributes.empty() || attributes.front().data == nullptr || attributes.front().data->count == 0U ||
        attributes.front().data->count > max_vertices) {
        throw std::runtime_error("EXT_mesh_gpu_instancing needs a mesh and a nonempty instance attribute stream.");
    }
    auto const         count = attributes.front().data->count;
    std::vector<float> translations, rotations, scales;
    for (auto const& attribute : attributes) {
        if (attribute.data == nullptr || attribute.data->count != count) {
            throw std::runtime_error("EXT_mesh_gpu_instancing attributes have inconsistent counts.");
        }
        auto const name = decoded_json_string(attribute.name);
        if (name == "TRANSLATION" || name == "SCALE") {
            if (attribute.data->component_type != cgltf_component_type_r_32f) {
                throw std::runtime_error("Instance translations and scales must use FLOAT components.");
            }
            auto& values = name == "TRANSLATION" ? translations : scales;
            if (!values.empty()) {
                throw std::runtime_error("EXT_mesh_gpu_instancing has a duplicate transform attribute.");
            }
            values = read_attribute(*attribute.data, cgltf_type_vec3, count);
        } else if (name == "ROTATION") {
            if (!rotations.empty() ||
                (attribute.data->component_type != cgltf_component_type_r_32f && !signed_normalized(*attribute.data))) {
                throw std::runtime_error("Instance rotations need FLOAT or normalized signed components.");
            }
            rotations = read_attribute(*attribute.data, cgltf_type_vec4, count);
        } else if (!name.starts_with('_')) {
            throw std::runtime_error("Unknown EXT_mesh_gpu_instancing attribute: " + name);
        }
    }
    std::vector<XMFLOAT4X4> result(count);
    auto const              reflect = XMMatrixScaling(1.0F, 1.0F, -1.0F);
    for (std::size_t index = 0U; index < count; ++index) {
        auto const translation = translations.empty() ? XMVectorZero()
                                                      : XMVectorSet(translations[index * 3U], translations[index * 3U + 1U],
                                                                    translations[index * 3U + 2U], 0.0F);
        auto const scale = scales.empty() ? XMVectorReplicate(1.0F)
                                          : XMVectorSet(scales[index * 3U], scales[index * 3U + 1U], scales[index * 3U + 2U], 0.0F);
        auto       rotation = rotations.empty() ? XMQuaternionIdentity()
                                                : XMVectorSet(rotations[index * 4U], rotations[index * 4U + 1U], rotations[index * 4U + 2U],
                                                              rotations[index * 4U + 3U]);
        auto const length = XMVectorGetX(XMVector4LengthSq(rotation));
        if (!std::isfinite(length) || length < 1e-20F) {
            throw std::runtime_error("An instanced glTF quaternion has zero length.");
        }
        rotation = XMQuaternionNormalize(rotation);
        auto const transform = reflect * XMMatrixAffineTransformation(scale, XMVectorZero(), rotation, translation) * reflect;
        XMStoreFloat4x4(&result[index], transform);
        if (!finite_affine(result[index]) || XMVectorGetX(XMMatrixDeterminant(transform)) == 0.0F) {
            throw std::runtime_error("An instanced glTF mesh has an invalid or singular transform.");
        }
    }
    return result;
}

std::shared_ptr<AnimationSetAsset> read_animation_source(cgltf_data const& data) {
    bool const morphs = std::ranges::any_of(std::span(data.meshes, data.meshes_count), [](cgltf_mesh const& mesh) {
        return mesh.primitives_count != 0U && mesh.primitives[0].targets_count != 0U;
    });
    if (data.animations_count == 0U && data.skins_count == 0U && !morphs) {
        return {};
    }
    if (data.nodes_count > std::numeric_limits<std::uint32_t>::max()) {
        throw std::runtime_error("The glTF animation hierarchy is too large.");
    }
    auto result = std::make_shared<AnimationSetAsset>();
    result->nodes.resize(data.nodes_count);
    result->materials.resize(data.materials_count);
    result->camera_count = static_cast<std::uint32_t>(data.cameras_count);
    result->light_count = static_cast<std::uint32_t>(data.lights_count);
    auto const reflect = XMMatrixScaling(1, 1, -1);
    for (std::size_t index = 0; index < data.nodes_count; ++index) {
        auto const& source = data.nodes[index];
        auto&       node = result->nodes[index];
        node.name = decoded_json_string(source.name);
        if (source.parent) {
            node.parent = static_cast<std::uint32_t>(cgltf_node_index(&data, source.parent));
        }
        node.translation =
            source.has_translation != 0 ? XMFLOAT3{source.translation[0], source.translation[1], -source.translation[2]} : XMFLOAT3{};
        node.rotation = source.has_rotation != 0
                            ? XMFLOAT4{-source.rotation[0], -source.rotation[1], source.rotation[2], source.rotation[3]}
                            : XMFLOAT4{0, 0, 0, 1};
        node.scale = source.has_scale != 0 ? XMFLOAT3{source.scale[0], source.scale[1], source.scale[2]} : XMFLOAT3{1, 1, 1};
        node.matrix_authored = source.has_matrix != 0;
        std::array<float, 16> local{};
        cgltf_node_transform_local(&source, local.data());
        XMFLOAT4X4 const matrix(local.data());
        XMStoreFloat4x4(&node.local_transform, reflect * XMLoadFloat4x4(&matrix) * reflect);
        if (source.skin) {
            node.skin = static_cast<std::uint32_t>(cgltf_skin_index(&data, source.skin));
        }
        if (source.camera) {
            node.camera = static_cast<std::uint32_t>(cgltf_camera_index(&data, source.camera));
        }
        if (source.light) {
            node.light = static_cast<std::uint32_t>(cgltf_light_index(&data, source.light));
            node.light_intensity = source.light->intensity;
        }
        if (source.mesh && source.mesh->primitives_count != 0U) {
            auto const count = source.mesh->primitives[0].targets_count;
            node.morph_weights.resize(count);
            if (source.weights_count != 0U) {
                if (source.weights_count != count) {
                    throw std::runtime_error("glTF node morph weights disagree with its targets.");
                }
                std::copy_n(source.weights, count, node.morph_weights.data());
            } else if (source.mesh->weights_count != 0U) {
                if (source.mesh->weights_count != count) {
                    throw std::runtime_error("glTF mesh morph weights disagree with its targets.");
                }
                std::copy_n(source.mesh->weights, count, node.morph_weights.data());
            }
        }
    }
    result->skins.resize(data.skins_count);
    for (std::size_t index = 0; index < data.skins_count; ++index) {
        auto const& source = data.skins[index];
        auto&       skin = result->skins[index];
        skin.name = decoded_json_string(source.name);
        skin.joints.reserve(source.joints_count);
        for (auto const* joint : std::span(source.joints, source.joints_count)) {
            if (!joint) {
                throw std::runtime_error("A glTF skin has a missing joint.");
            }
            skin.joints.push_back(static_cast<std::uint32_t>(cgltf_node_index(&data, joint)));
        }
        skin.inverse_bind_matrices.resize(source.joints_count);
        std::vector<float> matrices;
        if (source.inverse_bind_matrices) {
            if (source.inverse_bind_matrices->component_type != cgltf_component_type_r_32f) {
                throw std::runtime_error("glTF inverse bind matrices require FLOAT components.");
            }
            matrices = read_attribute(*source.inverse_bind_matrices, cgltf_type_mat4, source.joints_count);
        }
        for (std::size_t joint = 0; joint < source.joints_count; ++joint) {
            auto transform = XMMatrixIdentity();
            if (!matrices.empty()) {
                XMFLOAT4X4 const matrix(matrices.data() + joint * 16U);
                transform = reflect * XMLoadFloat4x4(&matrix) * reflect;
            }
            XMStoreFloat4x4(&skin.inverse_bind_matrices[joint], transform);
        }
    }
    auto const names = identify_sources(std::span<cgltf_animation const>(data.animations, data.animations_count), "Animation");
    for (std::size_t index = 0; index < data.animations_count; ++index) {
        auto const&   source = data.animations[index];
        AnimationClip clip{.name = names[index].name, .key = names[index].key, .tracks = {}};
        for (auto const& channel : std::span(source.channels, source.channels_count)) {
            if (!channel.sampler || !channel.sampler->input || !channel.sampler->output) {
                throw std::runtime_error("A glTF animation channel has no usable sampler.");
            }
            AnimationTrack track;
            auto const&    sampler = *channel.sampler;
            track.interpolation = sampler.interpolation == cgltf_interpolation_type_step     ? AnimationInterpolation::Step
                                  : sampler.interpolation == cgltf_interpolation_type_linear ? AnimationInterpolation::Linear
                                  : sampler.interpolation == cgltf_interpolation_type_cubic_spline
                                      ? AnimationInterpolation::CubicSpline
                                      : throw std::runtime_error("An animation sampler has an unsupported interpolation mode.");
            auto const segments = track.interpolation == AnimationInterpolation::CubicSpline ? 3U : 1U;
            if (sampler.input->component_type != cgltf_component_type_r_32f || sampler.input->normalized != 0) {
                throw std::runtime_error("glTF animation key times require unnormalized FLOAT values.");
            }
            track.times = read_attribute(*sampler.input, cgltf_type_scalar, sampler.input->count);
            track.values = read_attribute(*sampler.output, sampler.output->type, sampler.output->count);
            std::string pointer;
            for (auto const& extension : std::span(channel.extensions, channel.extensions_count)) {
                if (decoded_json_string(extension.name) == "KHR_animation_pointer") {
                    pointer = nlohmann::json::parse(extension.data).at("pointer").get<std::string>();
                }
            }
            if (!pointer.empty()) {
                // The extension targets ordinary properties; keep the relative
                // path so native evaluation shares the material/optics schema.
                static_cast<void>(nlohmann::json::json_pointer(pointer));
                auto read_target = [&](std::string_view prefix, AnimationTarget target, std::size_t count) {
                    if (!std::string_view(pointer).starts_with(prefix)) {
                        return false;
                    }
                    std::string_view remainder(pointer);
                    remainder.remove_prefix(prefix.size());
                    auto const slash = remainder.find('/');
                    if (slash == std::string_view::npos) {
                        throw std::runtime_error("An animation pointer must target a property.");
                    }
                    std::uint32_t target_index{};
                    auto const [end, error] = std::from_chars(remainder.data(), remainder.data() + slash, target_index);
                    if (error != std::errc{} || end != remainder.data() + slash || target_index >= count) {
                        throw std::runtime_error("An animation pointer references an invalid source object.");
                    }
                    track.target = target;
                    track.index = target_index;
                    track.property = remainder.substr(slash + 1U);
                    return true;
                };
                if (!read_target("/nodes/", AnimationTarget::Node, data.nodes_count) &&
                    !read_target("/materials/", AnimationTarget::Material, data.materials_count) &&
                    !read_target("/cameras/", AnimationTarget::Camera, data.cameras_count) &&
                    !read_target("/extensions/KHR_lights_punctual/lights/", AnimationTarget::Light, data.lights_count)) {
                    throw std::runtime_error("Unsupported glTF animation pointer target: " + pointer);
                }
                if (track.target == AnimationTarget::Node && track.property == "extensions/KHR_node_visibility/visible") {
                    track.property = "visibility";
                }
            } else {
                if (!channel.target_node) {
                    throw std::runtime_error("A glTF animation channel has no target node.");
                }
                track.index = static_cast<std::uint32_t>(cgltf_node_index(&data, channel.target_node));
                track.property = channel.target_path == cgltf_animation_path_type_translation ? "translation"
                                 : channel.target_path == cgltf_animation_path_type_rotation  ? "rotation"
                                 : channel.target_path == cgltf_animation_path_type_scale     ? "scale"
                                 : channel.target_path == cgltf_animation_path_type_weights
                                     ? "weights"
                                     : throw std::runtime_error("A glTF animation channel has an unsupported target path.");
            }
            auto const keys = track.times.size();
            if (keys == 0U || track.values.size() % (keys * segments) != 0U) {
                throw std::runtime_error("Animation values do not match the sampler key count.");
            }
            track.components = static_cast<std::uint32_t>(track.values.size() / (keys * segments));
            if (track.target == AnimationTarget::Node) {
                if (track.property == "translation") {
                    if (track.components != 3U) {
                        throw std::runtime_error("Animated translation needs VEC3 values.");
                    }
                    for (std::size_t component = 2U; component < track.values.size(); component += 3U) {
                        track.values[component] = -track.values[component];
                    }
                } else if (track.property == "rotation") {
                    if (track.components != 4U) {
                        throw std::runtime_error("Animated rotation needs VEC4 quaternion values.");
                    }
                    for (std::size_t component = 0; component < track.values.size(); component += 4U) {
                        track.values[component] = -track.values[component];
                        track.values[component + 1U] = -track.values[component + 1U];
                    }
                }
            }
            clip.duration_seconds = std::max(clip.duration_seconds, track.times.back());
            clip.tracks.push_back(std::move(track));
        }
        result->clips.push_back(std::move(clip));
    }
    validate_animation_set(*result);
    return result;
}

GltfAsset read_scene(cgltf_data const& data, MaterialReader& materials, SourcePayload& payload) {
    auto const     reflect = XMMatrixScaling(1.0F, 1.0F, -1.0F);
    constexpr auto identity = XMFLOAT4X4(1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.0F);
    std::vector<std::size_t>                     bases(data.meshes_count);
    std::vector<std::string>                     names(data.meshes_count);
    std::unordered_map<std::string, std::size_t> name_counts;
    std::size_t                                  total_primitives = 0U;
    for (std::size_t index = 0U; index < data.meshes_count; ++index) {
        bases[index] = total_primitives;
        names[index] = decoded_json_string(data.meshes[index].name);
        if (!names[index].empty()) {
            ++name_counts[names[index]];
        }
        if (data.meshes[index].primitives_count > max_vertices - total_primitives) {
            throw std::runtime_error("The glTF file exceeds the primitive count limit.");
        }
        total_primitives += data.meshes[index].primitives_count;
    }

    struct PendingNode {
        cgltf_node const*          node;
        XMFLOAT4X4                 parent;
        std::optional<std::size_t> parent_node;
    };
    std::vector<PendingNode> pending;
    auto const*              scene = data.scene;
    if (scene == nullptr && data.scenes_count != 0U) {
        scene = data.scenes;
    }
    if (scene != nullptr) {
        for (std::size_t index = scene->nodes_count; index != 0U; --index) {
            pending.push_back({.node = scene->nodes[index - 1U], .parent = identity, .parent_node = {}});
        }
    } else {
        for (std::size_t index = data.nodes_count; index != 0U; --index) {
            if (data.nodes[index - 1U].parent == nullptr) {
                pending.push_back({.node = &data.nodes[index - 1U], .parent = identity, .parent_node = {}});
            }
        }
    }

    GltfAsset result;
    read_cameras_lights(data, result);
    result.animation = read_animation_source(data);
    if (result.animation) {
        for (auto const& clip : result.animation->clips) {
            std::unordered_set<std::string> targets;
            std::size_t                     redundant = 0;
            for (auto const& track : clip.tracks) {
                auto const key =
                    std::to_string(static_cast<unsigned>(track.target)) + "/" + std::to_string(track.index) + "/" + track.property;
                redundant += !targets.insert(key).second;
            }
            if (redundant != 0) {
                result.diagnostics.push_back(
                    "Animation '" + clip.name + "' contains " + std::to_string(redundant) +
                    " duplicate material-pointer channels with identical curves. All channels were retained as equivalent assignments.");
            }
        }
    }
    auto const quantized = has_extension(data, "KHR_mesh_quantization");
    result.meshes.resize(total_primitives);
    result.material_sources.resize(total_primitives);
    result.mesh_sources.resize(data.meshes_count);
    auto const mesh_sources = identify_sources(std::span<cgltf_mesh const>(data.meshes, data.meshes_count), "Mesh");
    auto const material_sources = identify_sources(std::span<cgltf_material const>(data.materials, data.materials_count), "Material");
    auto const variant_sources = identify_sources(std::span<cgltf_material_variant const>(data.variants, data.variants_count), "Variant");
    std::unordered_map<cgltf_material const*, std::shared_ptr<SurfaceMaterial const>> surfaces;
    std::unordered_map<cgltf_material const*, std::size_t>                            variant_materials;
    auto const                                                                        variant_material = [&](cgltf_material const* source) {
        if (!source) {
            throw std::runtime_error("A glTF material variant mapping must reference a material.");
        }
        auto [entry, fresh] = variant_materials.try_emplace(source, result.material_sources.size());
        if (fresh) {
            auto [surface, unread] = surfaces.try_emplace(source);
            if (unread) {
                surface->second = std::make_shared<SurfaceMaterial const>(materials.read(source));
            }
            auto const  index = cgltf_material_index(&data, source);
            auto const& identity = material_sources.at(index);
            result.material_sources.push_back({.name = identity.name,
                                               .key = identity.key,
                                               .surface = surface->second,
                                               .source_index = static_cast<std::uint32_t>(index)});
        }
        return entry->second;
    };
    std::vector<std::uint8_t> visited(data.nodes_count);
    std::size_t               vertices = 0U;
    std::size_t               indices = 0U;
    while (!pending.empty()) {
        auto const [node, parent, parent_node] = pending.back();
        pending.pop_back();
        auto const node_index = cgltf_node_index(&data, node);
        if (visited[node_index] != 0U) {
            throw std::runtime_error("A glTF scene references a node more than once.");
        }
        visited[node_index] = 1U;

        std::array<float, 16U> source{};
        cgltf_node_transform_local(node, source.data());
        XMFLOAT4X4 const local(source.data());
        XMFLOAT4X4       world{};
        auto const       converted = reflect * XMLoadFloat4x4(&local) * reflect;
        auto const       transform = converted * XMLoadFloat4x4(&parent);
        XMStoreFloat4x4(&world, transform);
        if (!finite_affine(local) || !finite_affine(world)) {
            throw std::runtime_error("A glTF node has an invalid affine transform.");
        }
        GltfNode imported{.name = decoded_json_string(node->name), .parent = parent_node, .mesh = {}, .transform = {}};
        XMStoreFloat4x4(&imported.transform, converted);
        imported.visible = node_visible(*node);
        if (result.animation) {
            imported.animation_node = static_cast<std::uint32_t>(node_index);
        }
        if (node->camera != nullptr) {
            imported.camera = cgltf_camera_index(&data, node->camera);
        }
        if (node->light != nullptr) {
            imported.light = cgltf_light_index(&data, node->light);
        }
        auto const instance_transforms = read_instance_transforms(*node);
        if (node->mesh != nullptr) {
            if (float const determinant = XMVectorGetX(XMMatrixDeterminant(transform));
                !std::isfinite(determinant) || determinant == 0.0F) {
                throw std::runtime_error("An imported glTF mesh has a singular transform.");
            }
            auto const  source_mesh = cgltf_mesh_index(&data, node->mesh);
            auto const& mesh_name = names[source_mesh];
            auto        name = imported.name;
            if (name.empty()) {
                name = mesh_name;
            }
            if (name.empty()) {
                name = "Mesh " + std::to_string(node_index + 1U);
            }
            imported.name = name;
            imported.mesh = source_mesh;
            auto& catalog_mesh = result.mesh_sources[source_mesh];
            catalog_mesh.name = mesh_sources[source_mesh].name;
            catalog_mesh.key = mesh_sources[source_mesh].key;
            if (catalog_mesh.primitives.empty()) {
                // Keep unmapped named variants too: selecting one resets this
                // mesh to its ordinary defaults, as the source variant requires.
                for (auto const& variant : variant_sources) {
                    catalog_mesh.variants.push_back({.name = variant.name, .key = variant.key, .bindings = {}});
                }
            }
            auto const base = bases[source_mesh];
            for (std::size_t index = 0U; index < node->mesh->primitives_count; ++index) {
                auto const mesh_index = base + index;
                if (auto& mesh = result.meshes[mesh_index]; mesh == nullptr) {
                    auto const& source_primitive = node->mesh->primitives[index];
                    auto const [surface, fresh] = surfaces.try_emplace(source_primitive.material);
                    if (fresh) {
                        surface->second = std::make_shared<SurfaceMaterial const>(materials.read(source_primitive.material));
                    }
                    auto primitive = read_mesh(source_primitive, *surface->second, quantized);
                    catalog_mesh.primitives.push_back(mesh_index);
                    auto const material_identity = source_primitive.material != nullptr
                                                       ? material_sources[cgltf_material_index(&data, source_primitive.material)]
                                                       : SourceIdentity{.name = "Default material", .key = "default"};
                    result.material_sources[mesh_index] = {
                        .name = material_identity.name, .key = material_identity.key, .surface = surface->second};
                    if (source_primitive.material) {
                        result.material_sources[mesh_index].source_index =
                            static_cast<std::uint32_t>(cgltf_material_index(&data, source_primitive.material));
                    }
                    std::unordered_set<std::size_t> mapped_variants;
                    for (std::size_t mapping = 0; mapping < source_primitive.mappings_count; ++mapping) {
                        auto const& binding = source_primitive.mappings[mapping];
                        if (binding.variant >= catalog_mesh.variants.size() || !mapped_variants.insert(binding.variant).second) {
                            throw std::runtime_error("A glTF primitive has an invalid or duplicate material variant mapping.");
                        }
                        catalog_mesh.variants[binding.variant].bindings.push_back(
                            {.primitive = mesh_index, .material = variant_material(binding.material)});
                    }
                    for (std::size_t target = 0; target < primitive->morph_targets.size() && target < node->mesh->target_names_count;
                         ++target) {
                        primitive->morph_targets[target].name = decoded_json_string(node->mesh->target_names[target]);
                    }
                    primitive->source_mesh_name = mesh_name;
                    primitive->source_primitive_index = index;
                    primitive->source_name_unique = !mesh_name.empty() && name_counts.at(mesh_name) == 1U &&
                                                    std::ranges::none_of(mesh_name, [](unsigned char const value) { return value < 32U; });
                    mesh = std::move(primitive);
                    if (mesh->vertices.size() > max_vertices - vertices || mesh->indices.size() > max_indices - indices) {
                        throw std::runtime_error("The glTF scene exceeds the importer geometry limit.");
                    }
                    vertices += mesh->vertices.size();
                    indices += mesh->indices.size();
                }
                if (node->skin && (result.meshes[mesh_index]->skin_vertices.empty() ||
                                   std::ranges::any_of(result.meshes[mesh_index]->skin_influences, [&](MeshSkinInfluence const& influence) {
                                       return influence.joint >= node->skin->joints_count;
                                   }))) {
                    throw std::runtime_error("A skinned glTF mesh has missing influences or references a nonexistent joint.");
                }
                if (instance_transforms.empty()) {
                    result.instances.push_back(
                        {.name = node->mesh->primitives_count == 1U ? name : name + " / " + std::to_string(index + 1U),
                         .mesh = mesh_index,
                         .transform = world});
                }
            }
        }

        if (imported.name.empty()) {
            imported.name = "Node " + std::to_string(node_index + 1U);
        }
        auto const imported_index = result.nodes.size();
        auto const imported_mesh = imported.mesh;
        auto const imported_name = imported.name;
        if (!instance_transforms.empty()) {
            imported.mesh.reset();
        }
        result.nodes.push_back(std::move(imported));
        for (std::size_t instance = 0U; instance < instance_transforms.size(); ++instance) {
            auto const  name = imported_name + " / Instance " + std::to_string(instance + 1U);
            auto const& instance_transform = instance_transforms[instance];
            result.nodes.push_back(
                {.name = name,
                 .parent = imported_index,
                 .mesh = imported_mesh,
                 .transform = instance_transform,
                 .animation_node = result.animation ? std::optional(static_cast<std::uint32_t>(node_index)) : std::nullopt,
                 .animation_transform = false});
            XMFLOAT4X4 instance_world;
            XMStoreFloat4x4(&instance_world, XMLoadFloat4x4(&instance_transform) * transform);
            for (auto const primitive : result.mesh_sources.at(*imported_mesh).primitives) {
                result.instances.push_back({.name = name, .mesh = primitive, .transform = instance_world});
            }
        }
        for (std::size_t index = node->children_count; index != 0U; --index) {
            pending.push_back({.node = node->children[index - 1U], .parent = world, .parent_node = imported_index});
        }
    }

    read_image_based_environment(data, payload, result);
    if (result.nodes.empty()) {
        throw std::runtime_error("The selected glTF scene has no nodes.");
    }
    // Keep source keys independent of display names inferred from texture usage.
    auto image_sources = identify_sources(std::span<cgltf_image const>(data.images, data.images_count), {});
    for (auto const& texture : std::span(data.textures, data.textures_count)) {
        auto const* image = texture.has_basisu ? texture.basisu_image : texture.has_webp ? texture.webp_image : texture.image;
        if (image && texture.name) {
            auto& name = image_sources.at(cgltf_image_index(&data, image)).name;
            if (name.empty()) {
                name = decoded_json_string(texture.name);
            }
        }
    }
    std::unordered_map<ImageAsset const*, std::string> usage;
    for (auto const& material : result.material_sources) {
        if (!material.surface) {
            continue;
        }
        for (std::size_t slot = 0; slot < material_texture_count; ++slot) {
            auto const  property = static_cast<MaterialProperty>(static_cast<unsigned>(MaterialProperty::BaseColorTexture) + slot);
            auto const* image = material_texture(*material.surface, property).image.get();
            if (image && !usage.contains(image)) {
                auto role = utf8_path(material_property_metadata(property).label);
                if (auto const separator = role.find(" / "); separator != std::string::npos) {
                    role.replace(separator, 3, "-");
                }
                usage.emplace(image, material.name + " " + role);
            }
        }
    }
    for (std::size_t i = 0U; i < materials.images().size(); ++i) {
        if (auto const& image = materials.images()[i]) {
            auto& [name, key] = image_sources[i];
            if (name.empty()) {
                auto const* uri = data.images[i].uri;
                if (uri && *uri && !std::string_view(uri).starts_with("data:")) {
                    name = utf8_path(relative_uri_path(decoded_json_string(uri)).stem());
                } else if (auto const found = usage.find(image.get()); found != usage.end()) {
                    name = found->second;
                } else {
                    name = "Embedded image " + std::to_string(i + 1U);
                }
            }
            result.images.push_back({.image = image, .name = std::move(name), .key = std::move(key)});
        }
    }
    return result;
}
} // namespace

GltfAsset load_gltf(std::filesystem::path const& path, GltfSourceFile const& observe, bool include_unused_external_images,
                    ModelImportOptions import_options) try {
    TAJS_PROFILE_SCOPE_CATEGORY("Asset.Import.glTF", tajs::diagnostics::Category::Asset);
    auto const bytes = read_bytes(path, max_payload_bytes);
    if (observe) {
        observe(path.filename(), bytes);
    }
    constexpr cgltf_options options{};
    cgltf_data*             parsed = nullptr;
    if (auto const result = cgltf_parse(&options, bytes.data(), bytes.size(), &parsed); result != cgltf_result_success) {
        throw std::runtime_error(parse_error(result));
    }
    std::vector<Bytes>                                       buffers;
    std::unique_ptr<cgltf_data, decltype(&cgltf_free)> const data(parsed, &cgltf_free);
    if (decoded_json_string(data->asset.version) != "2.0" ||
        (data->asset.min_version != nullptr && decoded_json_string(data->asset.min_version) != "2.0")) {
        throw std::runtime_error("Only glTF asset version 2.0 is supported.");
    }
    constexpr std::string_view supported_extensions[]{
        "KHR_mesh_quantization",
        "KHR_draco_mesh_compression",
        "EXT_meshopt_compression",
        "KHR_meshopt_compression",
        "KHR_texture_basisu",
        "EXT_texture_webp",
        "EXT_mesh_gpu_instancing",
        "KHR_lights_punctual",
        "EXT_lights_image_based",
        "KHR_node_visibility",
        "KHR_animation_pointer",
        "KHR_materials_variants",
        "KHR_texture_transform",
        "KHR_materials_emissive_strength",
        "KHR_materials_ior",
        "KHR_materials_specular",
        "KHR_materials_clearcoat",
        "KHR_materials_sheen",
        "KHR_materials_transmission",
        "KHR_materials_volume",
        "KHR_materials_diffuse_transmission",
        "KHR_materials_dispersion",
        "KHR_materials_iridescence",
        "KHR_materials_anisotropy",
        "KHR_materials_retroreflection",
        "KHR_materials_scatter",
        "KHR_materials_pbrSpecularGlossiness",
        "KHR_materials_unlit",
        // Asset metadata does not affect rendering. Accept both the archived and current names.
        "KHR_xmp",
        "KHR_xmp_json_ld",
    };
    for (auto const* extension : std::span(data->extensions_required, data->extensions_required_count)) {
        if (auto const name = decoded_json_string(extension); !std::ranges::contains(supported_extensions, name)) {
            throw std::runtime_error("Required glTF extension is unsupported: " + name);
        }
    }
    for (auto const* extension : std::span(data->extensions_used, data->extensions_used_count)) {
        if (auto const name = decoded_json_string(extension);
            name.starts_with("KHR_materials_") && !std::ranges::contains(supported_extensions, name)) {
            core::log_format(core::LogLevel::Warning, "assets",
                             "glTF optional material extension {} is unsupported. Using supported material inputs.", name);
        }
    }
    if (std::ranges::any_of(std::span(data->materials, data->materials_count), [](cgltf_material const& material) {
            return material.has_ior != 0 && material.ior.ior == 0.0F && material.has_transmission != 0 &&
                   material.transmission.transmission_factor > 0.0F;
        })) {
        core::log(core::LogLevel::Warning, "assets", "glTF IOR zero uses reflection-only compatibility mode for specular transmission.");
    }
    SourcePayload payload(path.parent_path(), observe, import_options);
    load_buffers(*data, payload, buffers);
    decode_gltf_buffer_views(*data, max_payload_bytes);
    check_accessors(*data);
    if (auto const result = cgltf_validate(data.get()); result != cgltf_result_success) {
        throw std::runtime_error(parse_error(result));
    }
    MaterialReader materials(*data, payload);
    auto           asset = read_scene(*data, materials, payload);
    if (include_unused_external_images) {
        for (auto const& image : std::span(data->images, data->images_count)) {
            payload.include_external(image.uri);
        }
    }
    asset.import_options = import_options;
    asset.diagnostics.insert(asset.diagnostics.end(), payload.diagnostics().begin(), payload.diagnostics().end());
    core::log_path(core::LogLevel::Info, "assets", "Loaded glTF asset", path);
    return asset;
} catch (std::exception const& error) {
    core::log_path(core::LogLevel::Error, "assets", "Could not load glTF asset", path, error.what());
    throw;
}
} // namespace tajs::assets
