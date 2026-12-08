#include "engine/assets/gltf_codecs.h"

#include <cgltf/cgltf.h>
#include <meshoptimizer.h>
#include <draco/compression/decode.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace tajs::assets {
namespace {
using Json = nlohmann::json;

Json extension(std::span<cgltf_extension const> extensions, std::string_view name) {
    for (auto const& item : extensions) {
        if (item.name != nullptr && item.name == name) {
            auto value = Json::parse(item.data);
            if (!value.is_object()) {
                throw std::runtime_error("A glTF compression extension must be an object.");
            }
            return value;
        }
    }
    return {};
}

std::size_t unsigned_value(Json const& value, std::string_view field) {
    auto const& entry = value.at(field);
    if (!entry.is_number_unsigned() || entry.get<std::uint64_t>() > std::numeric_limits<std::size_t>::max()) {
        throw std::runtime_error("A glTF compression size/index is not a representable unsigned integer.");
    }
    return entry.get<std::size_t>();
}

struct MeshoptView {
    cgltf_buffer const* buffer{};
    std::size_t         offset{}, length{}, stride{}, count{};
    std::string_view    mode, filter;
};
} // namespace

bool gltf_compression_fallback(cgltf_buffer const& buffer) {
    for (std::string_view const name : {"EXT_meshopt_compression", "KHR_meshopt_compression"}) {
        auto const value = extension({buffer.extensions, buffer.extensions_count}, name);
        if (!value.is_null() && value.value("fallback", false)) {
            return true;
        }
    }
    return false;
}

void decode_gltf_buffer_views(cgltf_data& data, std::size_t const payload_limit) {
    std::size_t remaining = payload_limit;
    for (auto& view : std::span(data.buffer_views, data.buffer_views_count)) {
        MeshoptView compressed;
        auto const  khr = extension({view.extensions, view.extensions_count}, "KHR_meshopt_compression");
        std::string mode, filter;
        if (!khr.is_null()) {
            if (view.has_meshopt_compression != 0) {
                throw std::runtime_error("A glTF buffer view cannot use both KHR and EXT meshopt compression.");
            }
            auto const index = unsigned_value(khr, "buffer");
            if (index >= data.buffers_count) {
                throw std::runtime_error("A meshopt view references a nonexistent compressed buffer.");
            }
            mode = khr.at("mode").get<std::string>();
            filter = khr.value("filter", std::string("NONE"));
            compressed = {.buffer = &data.buffers[index],
                          .offset = khr.contains("byteOffset") ? unsigned_value(khr, "byteOffset") : 0U,
                          .length = unsigned_value(khr, "byteLength"),
                          .stride = unsigned_value(khr, "byteStride"),
                          .count = unsigned_value(khr, "count"),
                          .mode = mode,
                          .filter = filter};
        } else if (view.has_meshopt_compression != 0) {
            auto const&                ext = view.meshopt_compression;
            constexpr std::string_view modes[]{"INVALID", "ATTRIBUTES", "TRIANGLES", "INDICES"};
            constexpr std::string_view filters[]{"NONE", "OCTAHEDRAL", "QUATERNION", "EXPONENTIAL"};
            if (static_cast<std::size_t>(ext.mode) >= std::size(modes) || static_cast<std::size_t>(ext.filter) >= std::size(filters)) {
                throw std::runtime_error("An EXT meshopt view has an invalid mode or filter.");
            }
            compressed = {.buffer = ext.buffer,
                          .offset = ext.offset,
                          .length = ext.size,
                          .stride = ext.stride,
                          .count = ext.count,
                          .mode = modes[ext.mode],
                          .filter = filters[ext.filter]};
        } else {
            continue;
        }
        auto const& source = compressed;
        if (!source.buffer || !source.buffer->data || source.offset > source.buffer->size ||
            source.length > source.buffer->size - source.offset || source.length == 0U || source.stride == 0U || source.stride > 256U ||
            source.count == 0U || source.count > remaining / source.stride || view.size != source.count * source.stride ||
            (view.stride != 0U && view.stride != source.stride)) {
            throw std::runtime_error("A meshopt stream has invalid bounds, stride, count, or expansion size.");
        }
        bool const attributes = source.mode == "ATTRIBUTES";
        bool const triangles = source.mode == "TRIANGLES";
        if ((!attributes && !triangles && source.mode != "INDICES") || (attributes && source.stride % 4U != 0U) ||
            (!attributes && source.stride != 2U && source.stride != 4U) || (triangles && source.count % 3U != 0U) ||
            (!attributes && source.filter != "NONE")) {
            throw std::runtime_error("A meshopt stream uses an incompatible mode, stride, count, or filter.");
        }
        if ((source.filter == "OCTAHEDRAL" && source.stride != 4U && source.stride != 8U) ||
            (source.filter == "QUATERNION" && source.stride != 8U) ||
            (source.filter == "COLOR" && source.stride != 4U && source.stride != 8U) ||
            (source.filter != "NONE" && source.filter != "OCTAHEDRAL" && source.filter != "QUATERNION" && source.filter != "EXPONENTIAL" &&
             source.filter != "COLOR")) {
            throw std::runtime_error("A meshopt stream uses an invalid filter layout.");
        }
        // cgltf owns and frees buffer-view overrides through its configured allocator.
        view.data = data.memory.alloc_func(data.memory.user_data, view.size);
        if (!view.data) {
            throw std::bad_alloc();
        }
        remaining -= view.size;
        auto const* bytes = static_cast<unsigned char const*>(source.buffer->data) + source.offset;
        int const   decoded = attributes  ? meshopt_decodeVertexBuffer(view.data, source.count, source.stride, bytes, source.length)
                              : triangles ? meshopt_decodeIndexBuffer(view.data, source.count, source.stride, bytes, source.length)
                                          : meshopt_decodeIndexSequence(view.data, source.count, source.stride, bytes, source.length);
        if (decoded != 0) {
            throw std::runtime_error("A meshopt compressed stream is malformed or truncated.");
        }
        if (source.filter == "OCTAHEDRAL") {
            meshopt_decodeFilterOct(view.data, source.count, source.stride);
        }
        if (source.filter == "QUATERNION") {
            meshopt_decodeFilterQuat(view.data, source.count, source.stride);
        }
        if (source.filter == "EXPONENTIAL") {
            meshopt_decodeFilterExp(view.data, source.count, source.stride);
        }
        if (source.filter == "COLOR") {
            meshopt_decodeFilterColor(view.data, source.count, source.stride);
        }
    }
}

struct DecodedGltfPrimitive::Impl {
    cgltf_primitive                 primitive{};
    std::vector<cgltf_attribute>    attributes;
    std::vector<cgltf_accessor>     accessors;
    std::vector<cgltf_buffer_view>  views;
    std::vector<std::vector<float>> values;
    std::vector<std::uint32_t>      indices;
};

DecodedGltfPrimitive::DecodedGltfPrimitive(cgltf_primitive const& source, std::size_t const payload_limit)
    : impl_(std::make_unique<Impl>()) {
    auto const& compression = source.draco_mesh_compression;
    if (source.has_draco_mesh_compression == 0 || !compression.buffer_view || source.type != cgltf_primitive_type_triangles) {
        throw std::runtime_error("Draco import requires a compressed triangle primitive and buffer view.");
    }
    auto const* encoded = cgltf_buffer_view_data(compression.buffer_view);
    if (!encoded || compression.buffer_view->size == 0U || compression.buffer_view->size > payload_limit) {
        throw std::runtime_error("The Draco buffer view is empty or exceeds the import budget.");
    }
    draco::DecoderBuffer input;
    input.Init(reinterpret_cast<char const*>(encoded), compression.buffer_view->size);
    draco::Decoder decoder;
    auto           decoded = decoder.DecodeMeshFromBuffer(&input);
    if (!decoded.ok()) {
        throw std::runtime_error("Draco decoding failed: " + decoded.status().error_msg_string());
    }
    auto       mesh = std::move(decoded).value();
    auto const vertices = static_cast<std::size_t>(mesh->num_points());
    auto const faces = static_cast<std::size_t>(mesh->num_faces());
    if (vertices == 0U || vertices > payload_limit / (18U * sizeof(float)) || faces == 0U ||
        faces > payload_limit / (3U * sizeof(std::uint32_t)) || (source.indices && source.indices->count != faces * 3U)) {
        throw std::runtime_error("Draco geometry exceeds the import budget or disagrees with its glTF accessor counts.");
    }
    auto& result = *impl_;
    result.primitive = source;
    result.primitive.has_draco_mesh_compression = 0;
    result.attributes.assign(source.attributes, source.attributes + source.attributes_count);
    result.accessors.resize(source.attributes_count + 1U);
    result.views.resize(source.attributes_count + 1U);
    result.values.resize(source.attributes_count);
    std::size_t remaining = payload_limit;
    for (auto const& encoded_attribute : std::span(compression.attributes, compression.attributes_count)) {
        auto const encoded_id = reinterpret_cast<std::uintptr_t>(encoded_attribute.data);
        if (encoded_id == 0U || encoded_id - 1U > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("A Draco attribute identifier is out of range.");
        }
        auto const found = std::ranges::find_if(result.attributes, [&](cgltf_attribute const& attribute) {
            return attribute.name && encoded_attribute.name && attribute.type == encoded_attribute.type &&
                   attribute.index == encoded_attribute.index &&
                   std::string_view(attribute.name) == std::string_view(encoded_attribute.name);
        });
        auto const attribute_id = mesh->GetAttributeIdByUniqueId(static_cast<std::uint32_t>(encoded_id - 1U));
        auto*      attribute = attribute_id >= 0 ? mesh->attribute(attribute_id) : nullptr;
        if (found == result.attributes.end() || !found->data || !attribute) {
            throw std::runtime_error("A compressed Draco attribute is absent from its stream or glTF primitive.");
        }
        auto const  slot = static_cast<std::size_t>(found - result.attributes.begin());
        auto const& original = *found->data;
        auto const  components = cgltf_num_components(original.type);
        if (original.count != vertices || components == 0U || components > 4U || attribute->num_components() != components ||
            vertices > remaining / (components * sizeof(float)) || !result.values[slot].empty()) {
            throw std::runtime_error("Draco attribute storage disagrees with its glTF accessor.");
        }
        auto& values = result.values[slot];
        values.resize(vertices * components);
        remaining -= values.size() * sizeof(float);
        attribute->set_normalized(original.normalized != 0);
        for (std::size_t vertex = 0U; vertex < vertices; ++vertex) {
            if (!attribute->ConvertValue(attribute->mapped_index(draco::PointIndex(static_cast<std::uint32_t>(vertex))),
                                         static_cast<std::int8_t>(components), values.data() + vertex * components)) {
                throw std::runtime_error("A Draco attribute cannot be converted to its declared glTF values.");
            }
        }
        auto& view = result.views[slot];
        view.size = values.size() * sizeof(float);
        view.stride = components * sizeof(float);
        view.data = values.data();
        auto& accessor = result.accessors[slot];
        accessor = original;
        accessor.buffer_view = &view;
        accessor.offset = 0U;
        accessor.stride = view.stride;
        accessor.component_type = cgltf_component_type_r_32f;
        accessor.normalized = 0;
        accessor.is_sparse = 0;
        found->data = &accessor;
    }
    result.indices.resize(faces * 3U);
    for (std::size_t face = 0U; face < faces; ++face) {
        auto const& triangle = mesh->face(draco::FaceIndex(static_cast<std::uint32_t>(face)));
        for (unsigned corner = 0U; corner < 3U; ++corner) {
            result.indices[face * 3U + corner] = triangle[corner].value();
        }
    }
    auto& view = result.views.back();
    view.size = result.indices.size() * sizeof(std::uint32_t);
    view.stride = sizeof(std::uint32_t);
    view.data = result.indices.data();
    auto& indices = result.accessors.back();
    indices.buffer_view = &view;
    indices.type = cgltf_type_scalar;
    indices.component_type = cgltf_component_type_r_32u;
    indices.count = result.indices.size();
    indices.stride = sizeof(std::uint32_t);
    result.primitive.indices = &indices;
    result.primitive.attributes = result.attributes.data();
}

DecodedGltfPrimitive::~DecodedGltfPrimitive() = default;
cgltf_primitive const& DecodedGltfPrimitive::get() const { return impl_->primitive; }
} // namespace tajs::assets
