#include "engine/assets/mesh_stream.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/assets/density_grid.h"
#include "engine/assets/absorption_spectrum.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/assets/canonical_mesh_codec.h"

#include "engine/platform/native_file_transaction.h"

#include "engine/platform/image.h"
#include "engine/platform/import_scratch.h"
#include "engine/assets/material_edit.h"
#include "engine/assets/import_material_codec.h"
#include "engine/assets/animation_codec.h"
#include "engine/entity_graph/native_graph_json.h"

#include <nlohmann/json.hpp>
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <set>
#include <mutex>
#include <bit>
#include <fstream>
#include <functional>
#include <limits>
#include <spanstream>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <unordered_set>

namespace tajs::assets {
namespace {
using Json = nlohmann::json;
using MaterialMask = std::bitset<material_property_count>;

constexpr std::uint64_t                    schema_version = 2U;
constexpr std::uint64_t                    mesh_bulk_version = 5U;
constexpr std::size_t                      first_texture = static_cast<std::size_t>(MaterialProperty::BaseColorTexture);
constexpr auto                             all_material_properties = ~MaterialMask{};
constexpr std::array<std::string_view, 8U> asset_kinds{"static_mesh",         "material", "material_instance", "texture_2d",
                                                       "environment_texture", "scene",    "animation_set",     "terrain"};
constexpr std::array<std::string_view, 3U> color_spaces{"automatic", "srgb", "linear"};
constexpr std::array<std::string_view, 9U> texture_groups{
    "unused", "color", "normal", "masks", "alpha_color", "occlusion", "metallic_roughness", "mixed", "preserve"};
constexpr std::array<std::string_view, 7U> compressions{"none", "bc1", "bc3", "bc5", "bc7", "bc4", "bc5_metallic_roughness"};
constexpr std::array<std::string_view, 3U> addresses{"repeat", "clamp", "mirror"};
constexpr std::array<std::string_view, 2U> texture_filters{"linear", "nearest"};
constexpr std::array<std::string_view, 3U> mip_filters{"linear", "nearest", "none"};
constexpr std::array<std::string_view, 5U> roughness_channels{"one", "r", "g", "b", "a"};
constexpr std::array<std::string_view, 2U> import_source_modes{"standalone", "managed"};
constexpr std::string_view                 hex_digits = "0123456789abcdef";

template <class Enum, std::size_t Count> Enum read_enum(Json const& value, std::array<std::string_view, Count> const& options) {
    auto const name = value.get<std::string>();
    auto const found = std::ranges::find(options, name);
    if (found == options.end()) {
        throw std::runtime_error("Unknown native asset option '" + name + "'.");
    }
    return static_cast<Enum>(found - options.begin());
}

std::uint64_t read_unsigned(Json const& value, std::uint64_t const maximum = (std::numeric_limits<std::uint64_t>::max)()) {
    if (!value.is_number_unsigned() || value.get<std::uint64_t>() > maximum) {
        throw std::runtime_error("Invalid unsigned number in a native asset.");
    }
    return value.get<std::uint64_t>();
}

Json const& read_array(Json const& value) {
    if (!value.is_array()) {
        throw std::runtime_error("Expected an array in a native asset.");
    }
    return value;
}

Json const& read_object(Json const& value) {
    if (!value.is_object()) {
        throw std::runtime_error("Expected an object in a native asset.");
    }
    return value;
}

float read_number(Json const& value) {
    if (!value.is_number()) {
        throw std::runtime_error("Expected a number in a native asset material.");
    }
    return value.get<float>();
}

AssetId read_id(Json const& value) {
    auto const id = parse_asset_id(value.get<std::string>());
    if (!id) {
        throw std::runtime_error("A native asset identity cannot be zero.");
    }
    return id;
}

AssetId read_optional_id(Json const& value) { return value.is_null() ? AssetId{} : read_id(value); }
Json write_optional_id(AssetId const id) { return id ? Json(asset_id_string(id)) : Json(nullptr); }

std::filesystem::path read_path(Json const& value) {
    auto const utf8 = value.get<std::string>();
    if (utf8.find('\0') != std::string::npos) {
        throw std::runtime_error("An asset path contains a null character.");
    }
    return {std::u8string(utf8.begin(), utf8.end())};
}

std::string path_string(std::filesystem::path const& path) {
    auto const utf8 = path.generic_u8string();
    return {reinterpret_cast<char const*>(utf8.data()), utf8.size()};
}

void check_mesh_definition(std::optional<ImportProvenance> const& source, bool present) {
    // OBJ v2 is the first importer that publishes authored polygon boundaries.
    // Never substitute the indexed cache for a missing source definition.
    if (!present && source &&
        (((source->importer == "obj" || source->importer == "fbx" || source->importer == "pbrt") && source->importer_version >= 2U) ||
         (source->importer == "gltf" && source->importer_version >= 3U))) {
        throw std::invalid_argument("An imported mesh is missing its canonical geometry.");
    }
}

NativeAssetMetadata read_metadata(Json const& document) {
    if (read_unsigned(document.at("schema_version"), schema_version) == 0U) {
        throw std::runtime_error("Unsupported native asset schema version.");
    }
    NativeAssetMetadata metadata{};
    metadata.id = read_id(document.at("id"));
    metadata.kind = read_enum<AssetKind>(document.at("kind"), asset_kinds);
    if (metadata.kind == AssetKind::StaticMesh && document.contains("payload") && document.at("payload").contains("terrain")) {
        metadata.kind = AssetKind::Terrain;
    }
    metadata.name = document.at("name").get<std::string>();
    metadata.revision = read_unsigned(document.at("revision"));
    if (metadata.revision == 0U || metadata.name.find_first_not_of(" \t") == std::string::npos ||
        metadata.name.find_first_of("\r\n/\\") != std::string::npos || metadata.name.find('\0') != std::string::npos) {
        throw std::runtime_error("Invalid native asset name or revision.");
    }
    if (auto const source = document.find("source"); source != document.end()) {
        metadata.source = read_path(source->at("path"));
        metadata.source_key = source->at("object").get<std::string>();
        if (metadata.source.empty()) {
            throw std::runtime_error("An import provenance needs a source path.");
        }
        if (source->contains("group")) {
            auto const& options = source->at("options");
            auto        provenance =
                ImportProvenance{.group = read_id(source->at("group")),
                                 .importer = source->at("importer").get<std::string>(),
                                 .importer_version = static_cast<std::uint32_t>(read_unsigned(source->at("importer_version"), UINT32_MAX)),
                                 .fingerprint = source->at("fingerprint").get<std::string>(),
                                 .imported_graph = source->value("imported_graph", std::string{}),
                                 .original_source = read_path(source->at("original_path")),
                                 .mode = read_enum<ImportSourceMode>(options.at("source_mode"), import_source_modes),
                                 .allow_index_matches = options.at("allow_index_matches").get<bool>(),
                                 .allow_missing_textures = options.value("allow_missing_textures", false),
                                 .import_state = source->value("import_state", std::string{})};
            auto const is_hash = [](std::string_view const value) {
                return value.size() == 64U && value.find_first_not_of(hex_digits) == std::string_view::npos;
            };
            if (provenance.importer_version == 0U || provenance.importer.empty() || provenance.original_source.empty() ||
                (!provenance.fingerprint.empty() && !is_hash(provenance.fingerprint)) ||
                (!provenance.imported_graph.empty() && !is_hash(provenance.imported_graph))) {
                throw std::runtime_error("Invalid native asset import provenance.");
            }
            for (bool archived : {false, true}) {
                auto const snapshot = source->find(archived ? "snapshot" : "inputs");
                if (snapshot == source->end())
                    continue;
                if (!snapshot->is_array() || snapshot->empty())
                    throw std::runtime_error("Invalid import snapshot.");
                std::set<std::filesystem::path, project::native_files::PathLess> paths;
                for (auto const& value : *snapshot) {
                    auto path = read_path(value.at("path"));
                    auto hash = value.at("sha256").get<std::string>();
                    auto size = read_unsigned(value.at("bytes"), UINT32_MAX);
                    if (path.has_root_path() || !path.has_filename() || path == L"." || path == L".." || path != path.lexically_normal() ||
                        path.native().find(L':') != std::wstring::npos || !paths.emplace(path).second || !is_hash(hash) ||
                        (!size && hash != hash_asset_bytes({})))
                        throw std::runtime_error("Invalid source snapshot entry.");
                    (archived ? provenance.snapshot.files : provenance.inputs).push_back({std::move(path), std::move(hash), size});
                }
                if (!archived) {
                    if (!paths.contains(metadata.source.filename()))
                        throw std::runtime_error("Missing primary import input.");
                    continue;
                }
                auto& primary = provenance.snapshot.primary;
                primary = source->contains("snapshot_primary") ? read_path(source->at("snapshot_primary")) : metadata.source.filename();
                if (primary != primary.filename() || !paths.contains(primary))
                    throw std::runtime_error("Missing primary file in source snapshot.");
            }
            metadata.import_provenance = std::move(provenance);
        }
    }
    if (metadata.kind == AssetKind::StaticMesh && document.contains("payload")) {
        check_mesh_definition(metadata.import_provenance, document.at("payload").contains("canonical"));
    }
    if (auto const payload = document.find("payload"); metadata.kind == AssetKind::Texture2D && payload != document.end()) {
        metadata.texture_compression = read_enum<TextureCompression>(payload->at("compression"), compressions);
        if (auto const extent = payload->find("extent"); extent != payload->end()) {
            if (!extent->is_array() || extent->size() != 2U) {
                throw std::runtime_error("A texture extent needs width and height.");
            }
            auto const width = read_unsigned(extent->at(0U), 16'384U);
            auto const height = read_unsigned(extent->at(1U), 16'384U);
            if (width == 0U || height == 0U) {
                throw std::runtime_error("A texture extent must be positive.");
            }
            metadata.texture_extent = {.width = static_cast<unsigned>(width), .height = static_cast<unsigned>(height)};
        }
    }
    return metadata;
}

std::string digest(std::span<std::uint8_t const> bytes) {
    struct Algorithm {
        BCRYPT_ALG_HANDLE handle{};
        Algorithm() {
            if (BCryptOpenAlgorithmProvider(&handle, BCRYPT_SHA256_ALGORITHM, nullptr, 0U) < 0) {
                handle = nullptr;
            }
        }

        ~Algorithm() {
            if (handle != nullptr) {
                static_cast<void>(BCryptCloseAlgorithmProvider(handle, 0U));
            }
        }
    };
    static Algorithm const        sha256;
    std::array<std::uint8_t, 32U> hash{};
    struct Hash {
        BCRYPT_HASH_HANDLE handle{};
        ~Hash() {
            if (handle) {
                BCryptDestroyHash(handle);
            }
        }
    } state;
    if (!sha256.handle || BCryptCreateHash(sha256.handle, &state.handle, nullptr, 0, nullptr, 0, 0) < 0) {
        throw std::runtime_error("Could not initialize native asset hash.");
    }
    while (!bytes.empty()) {
        auto const size = static_cast<ULONG>(std::min<std::size_t>(bytes.size(), 4U << 20));
        if (BCryptHashData(state.handle, const_cast<PUCHAR>(bytes.data()), size, 0) < 0) {
            throw std::runtime_error("Could not hash native asset block.");
        }
        bytes = bytes.subspan(size);
    }
    if (BCryptFinishHash(state.handle, hash.data(), static_cast<ULONG>(hash.size()), 0) < 0) {
        throw std::runtime_error("Could not finalize native asset hash.");
    }
    std::string result;
    result.reserve(hash.size() * 2U);
    for (unsigned const byte : hash) {
        result.push_back(hex_digits[byte >> 4U]);
        result.push_back(hex_digits[byte & 15U]);
    }
    return result;
}

std::vector<std::uint8_t> load_bulk(project::ObjectAccess const& project_root, Json const& reference) {
    if (!project_root.read) {
        auto const& encoded = reference.at("inline").get_ref<std::string const&>();
        if (encoded.size() % 2U != 0U || encoded.size() / 2U > UINT32_MAX || encoded.find_first_not_of(hex_digits) != std::string::npos) {
            throw std::invalid_argument("Invalid in-memory native asset bulk data.");
        }
        std::vector<std::uint8_t> bytes(encoded.size() / 2U);
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            bytes[i] = static_cast<std::uint8_t>(hex_digits.find(encoded[i * 2U]) * 16U + hex_digits.find(encoded[i * 2U + 1U]));
        }
        return bytes;
    }
    auto const hash = reference.at("sha256").get<std::string>();
    auto const size = read_unsigned(reference.at("bytes"), (std::numeric_limits<ULONG>::max)());
    return project_root.read(hash, size);
}

void read_samples(project::ObjectAccess const& access, Json const& ref, std::span<float> samples) {
    static_assert(std::endian::native == std::endian::little && sizeof(float) == 4);
    if (access.stream) {
        auto const size = read_unsigned(ref.at("bytes"), UINT32_MAX);
        if (size != samples.size_bytes())
            throw std::runtime_error("Native sample count mismatch.");
        auto input = access.stream(ref.at("sha256").get<std::string>(), size);
        if (!input->read(reinterpret_cast<char*>(samples.data()), static_cast<std::streamsize>(size)))
            throw std::runtime_error("Truncated sample data.");
    } else {
        auto bytes = load_bulk(access, ref);
        if (bytes.size() != samples.size_bytes())
            throw std::runtime_error("Native sample count mismatch.");
        std::memcpy(samples.data(), bytes.data(), bytes.size());
    }
}

Json publish_bulk(project::ObjectAccess const& project_root, std::span<std::uint8_t const> bytes) {
    if (bytes.empty()) {
        throw std::runtime_error("A native asset bulk payload cannot be empty.");
    }
    if (!project_root.write) {
        std::string inline_data;
        inline_data.reserve(bytes.size() * 2U);
        for (auto const byte : bytes) {
            inline_data.push_back(hex_digits[byte >> 4U]);
            inline_data.push_back(hex_digits[byte & 15U]);
        }
        return {{"inline", std::move(inline_data)}};
    }
    auto const hash = digest(bytes);
    project_root.write(hash, bytes);
    return {{"sha256", hash}, {"bytes", bytes.size()}};
}

Json encode_mesh_bulk(project::ObjectAccess const& project_root, std::uint64_t estimated_size,
                      std::function<void(std::ostream&)> const& encode) {
    if (project_root.write && estimated_size >= (4U << 20)) {
        Json reference;
        platform::spool_import_product(encode, [&](std::span<std::uint8_t const> bytes) { reference = publish_bulk(project_root, bytes); });
        return reference;
    }
    std::ostringstream output(std::ios::binary);
    encode(output);
    auto const bytes = output.view();
    return publish_bulk(project_root, {reinterpret_cast<std::uint8_t const*>(bytes.data()), bytes.size()});
}

template <class Decode> auto decode_mesh_bulk(project::ObjectAccess const& project_root, Json const& reference, Decode const& decode) {
    if (project_root.stream) {
        auto const size = read_unsigned(reference.at("bytes"), UINT32_MAX);
        auto       input = project_root.stream(reference.at("sha256").get<std::string>(), size);
        return decode(*input, size);
    }
    auto             bytes = load_bulk(project_root, reference);
    std::ispanstream input(std::span(reinterpret_cast<char*>(bytes.data()), bytes.size()), std::ios::binary);
    return decode(input, bytes.size());
}

Json write_mapping(TextureMapping const& binding, bool expand_defaults) {
    Json result{{"texcoord", binding.texcoord},
                {"address_u", addresses.at(static_cast<std::size_t>(binding.address_u))},
                {"address_v", addresses.at(static_cast<std::size_t>(binding.address_v))}};
    if (expand_defaults || binding.transform != TextureTransform{}) {
        result["transform"] = {
            {"offset", binding.transform.offset}, {"scale", binding.transform.scale}, {"rotation", binding.transform.rotation}};
    }
    if (expand_defaults || binding.sampling != TextureSampling{}) {
        result["sampling"] = {{"minification", texture_filters.at(static_cast<std::size_t>(binding.sampling.minification))},
                              {"magnification", texture_filters.at(static_cast<std::size_t>(binding.sampling.magnification))},
                              {"mipmaps", mip_filters.at(static_cast<std::size_t>(binding.sampling.mipmaps))}};
    }
    return result;
}

Json write_binding(AssetTextureBinding const& binding, bool const expand_defaults) {
    if (!binding.texture) {
        return nullptr;
    }
    auto result = write_mapping(texture_mapping(binding), expand_defaults);
    result["texture"] = asset_id_string(binding.texture);
    if (expand_defaults) {
        result["metallic_roughness"] = nullptr;
    }
    if (binding.metallic_roughness) {
        auto const& expression = *binding.metallic_roughness;
        result["metallic_roughness"] = {
            {"roughness_channel", roughness_channels.at(static_cast<std::size_t>(expression.channels.roughness))},
            {"metallic_channel", roughness_channels.at(static_cast<std::size_t>(expression.channels.metallic))},
            {"invert_roughness", expression.channels.invert_roughness}};
        if (expression.metallic_texture)
            result["metallic_roughness"]["metallic_texture"] = asset_id_string(expression.metallic_texture);
        if (expression.metallic_mapping)
            result["metallic_roughness"]["metallic_mapping"] = write_mapping(*expression.metallic_mapping, expand_defaults);
        if (expression.compression)
            result["metallic_roughness"]["compression"] = compressions.at(static_cast<std::size_t>(*expression.compression));
    }
    return result;
}

template <class Binding> void read_mapping(Json const& serialized, Binding& binding) {
    binding.texcoord = static_cast<unsigned>(read_unsigned(serialized.at("texcoord"), 1U));
    binding.address_u = read_enum<TextureAddress>(serialized.at("address_u"), addresses);
    binding.address_v = read_enum<TextureAddress>(serialized.at("address_v"), addresses);
    if (auto const transform = serialized.find("transform"); transform != serialized.end()) {
        read_object(*transform);
        binding.transform.offset = transform->value("offset", std::array<float, 2U>{0, 0});
        binding.transform.scale = transform->value("scale", std::array<float, 2U>{1, 1});
        binding.transform.rotation = transform->value("rotation", 0.0F);
    }
    if (auto const sampling = serialized.find("sampling"); sampling != serialized.end()) {
        read_object(*sampling);
        binding.sampling.minification = read_enum<TextureFilter>(sampling->at("minification"), texture_filters);
        binding.sampling.magnification = read_enum<TextureFilter>(sampling->at("magnification"), texture_filters);
        binding.sampling.mipmaps = read_enum<TextureMipFilter>(sampling->at("mipmaps"), mip_filters);
    }
}

AssetTextureBinding read_binding(Json const& serialized, MaterialProperty property) {
    if (serialized.is_null()) {
        return {};
    }
    AssetTextureBinding binding{.texture = read_id(serialized.at("texture"))};
    read_mapping(serialized, binding);
    if (auto const expression = serialized.find("metallic_roughness"); expression != serialized.end()) {
        read_object(*expression);
        binding.metallic_roughness = MetallicRoughnessExpression{
            .channels = {.roughness = read_enum<RoughnessChannel>(expression->at("roughness_channel"), roughness_channels),
                         .metallic = read_enum<RoughnessChannel>(expression->at("metallic_channel"), roughness_channels),
                         .invert_roughness = expression->at("invert_roughness").get<bool>()},
            .metallic_texture = expression->contains("metallic_texture") ? read_id(expression->at("metallic_texture")) : AssetId{}};
        if (auto const mapping = expression->find("metallic_mapping"); mapping != expression->end())
            read_mapping(*mapping, binding.metallic_roughness->metallic_mapping.emplace());
        if (auto const codec = expression->find("compression"); codec != expression->end())
            binding.metallic_roughness->compression = read_enum<TextureCompression>(*codec, compressions);
        if (property != MaterialProperty::MetallicRoughnessTexture || !binding.metallic_roughness->valid(binding.texture)) {
            throw std::runtime_error("Invalid native metallic and roughness texture expression.");
        }
    }
    return binding;
}

Json write_material(MaterialAsset const& asset, MaterialMask const& active, bool const include_cleared_bindings,
                    bool const expand_defaults = false) {
    auto result = Json::object();
    for (std::size_t index = 0U; index < material_properties.size(); ++index) {
        if (!active.test(index)) {
            continue;
        }
        auto const property = static_cast<MaterialProperty>(index);
        auto const key = material_properties[index].name;
        if (is_material_texture(property)) {
            if (auto const& binding = asset.textures[index - first_texture]; binding.texture || include_cleared_bindings) {
                result[key] = write_binding(binding, expand_defaults);
            }
            continue;
        }
        result[key] = std::visit(
            []<class T>(T const& value) -> Json {
                if constexpr (std::is_same_v<T, DirectX::XMFLOAT3>) {
                    return Json::array({value.x, value.y, value.z});
                } else {
                    return value;
                }
            },
            material_property_value(asset.surface, property));
    }
    return result;
}

MaterialAsset read_material(Json const& serialized, MaterialMask& present) {
    MaterialAsset result{};
    for (auto const& [key, value] : read_object(serialized).items()) {
        auto const found = std::ranges::find(material_properties, key, &MaterialPropertyMetadata::name);
        if (found == material_properties.end()) {
            throw std::runtime_error("Unknown native material property '" + key + "'.");
        }
        auto const index = static_cast<std::size_t>(found - material_properties.begin());
        auto const property = static_cast<MaterialProperty>(index);
        static_cast<void>(present.set(index));
        switch (found->kind) {
            case MaterialPropertyKind::Number:
                static_cast<void>(material_detail::set_value(result.surface, property, read_number(value)));
                break;
            case MaterialPropertyKind::Color: {
                if (read_array(value).size() != 3U) {
                    throw std::runtime_error("A native material color needs three values.");
                }
                DirectX::XMFLOAT3 const color{read_number(value[0U]), read_number(value[1U]), read_number(value[2U])};
                static_cast<void>(material_detail::set_value(result.surface, property, color));
                break;
            }
            case MaterialPropertyKind::Toggle:
                static_cast<void>(material_detail::set_value(result.surface, property, value.get<bool>()));
                break;
            case MaterialPropertyKind::Texture:
                result.textures[index - first_texture] = read_binding(value, property);
                break;
        }
    }
    validate_material_parameters(result.surface);
    return result;
}

std::vector<MaterialSlot> read_material_slots(Json const& payload) {
    std::vector<MaterialSlot>       result;
    std::unordered_set<std::string> slot_names;
    std::unordered_set<std::string> slot_ids;
    for (auto const& slot : read_array(payload.at("material_slots"))) {
        auto const name = slot.at("name").get<std::string>();
        if (name.find_first_not_of(" \t") == std::string::npos || name.find_first_of("\r\n") != std::string::npos ||
            name.find('\0') != std::string::npos || !slot_names.insert(name).second) {
            throw std::runtime_error("A native mesh needs distinct, single-line slot names.");
        }
        result.push_back({.name = name,
                          .material = read_optional_id(slot.at("material")),
                          .id = slot.value("id", name),
                          .source_key = slot.value("source_key", std::string{})});
        if (auto const& id = result.back().identifier();
            !slot_ids.insert(id).second || id.find_first_not_of(" \t\r\n") == std::string::npos || id.find('\0') != std::string::npos) {
            throw std::runtime_error("A native mesh needs distinct material slot IDs.");
        }
    }
    return result;
}

std::vector<MaterialVariant> read_material_variants(Json const& payload, std::span<MaterialSlot const> slots) {
    std::vector<MaterialVariant> result;
    auto const                   source = payload.find("material_variants");
    if (source == payload.end()) {
        return result;
    }
    std::unordered_set<std::string> identities;
    for (auto const& entry : read_array(*source)) {
        MaterialVariant variant{.name = entry.at("name").get<std::string>(), .key = entry.at("key").get<std::string>(), .materials = {}};
        if (variant.name.empty() || variant.key.empty() || !identities.insert(variant.key).second) {
            throw std::runtime_error("Native material variants need names and distinct source identities.");
        }
        std::unordered_set<std::string> mapped;
        for (auto const& mapping : read_array(entry.at("materials"))) {
            auto const slot = mapping.at("slot").get<std::string>();
            if (!std::ranges::contains(slots, slot, &MaterialSlot::identifier) || !mapped.insert(slot).second) {
                throw std::runtime_error("A native material variant references an unknown or duplicate slot.");
            }
            variant.materials.push_back({.slot = slot, .material = read_id(mapping.at("material"))});
        }
        result.push_back(std::move(variant));
    }
    return result;
}

void inspect_dependencies(NativeAssetMetadata& metadata, Json const& payload) {
    auto&      dependencies = metadata.dependencies;
    auto const include_textures = [&](Json const& parameters) {
        MaterialMask present;
        for (auto const material = read_material(parameters, present); auto const& binding : material.textures) {
            dependencies.push_back(binding.texture);
            if (binding.metallic_roughness)
                dependencies.push_back(binding.metallic_roughness->metallic_texture);
        }
    };
    switch (metadata.kind) {
        case AssetKind::Terrain:
        case AssetKind::StaticMesh: {
            if (auto const paint = payload.find("paint"); paint != payload.end()) {
                dependencies.push_back(read_id(paint->at("material")));
            }
            if (auto const layers = payload.find("paint_layers"); layers != payload.end()) {
                for (auto const& layer : read_array(*layers))
                    dependencies.push_back(read_id(layer.at("material")));
            }
            auto const slots = read_material_slots(payload);
            for (auto const& slot : slots) {
                dependencies.push_back(slot.material);
                metadata.mesh_slots.push_back(slot.identifier());
            }
            for (auto const& variant : read_material_variants(payload, slots)) {
                for (auto const& binding : variant.materials) {
                    dependencies.push_back(binding.material);
                }
            }
            break;
        }
        case AssetKind::Material:
            include_textures(payload.at("parameters"));
            break;
        case AssetKind::MaterialInstance:
            dependencies.push_back(read_id(payload.at("parent")));
            include_textures(payload.at("overrides"));
            break;
        case AssetKind::Scene: {
            auto graph = scene::native_graph_json::inspect(payload.at("graph"));
            dependencies = std::move(graph.dependencies);
            scene::native_graph_json::inspect_scene_settings(payload.at("settings"), dependencies);
            metadata.slot_references = std::move(graph.mesh_slots);
            return;
        }
        case AssetKind::AnimationSet:
            for (auto const& material : payload.at("materials")) {
                dependencies.push_back(read_optional_id(material));
            }
            break;
        case AssetKind::Texture2D:
        case AssetKind::EnvironmentTexture:
            break;
    }
    static_cast<void>(std::erase(dependencies, AssetId{}));
    std::ranges::sort(dependencies);
    auto const duplicate = std::ranges::unique(dependencies);
    static_cast<void>(dependencies.erase(duplicate.begin(), duplicate.end()));
}

Json write_terrain(TerrainSource const& source, project::ObjectAccess const& project_root) {
    validate_terrain(source);
    Json result{{"version", source.cutout_cells.empty() ? 2U : 3U},
                {"columns", source.columns},
                {"rows", source.rows},
                {"width_m", source.width_m},
                {"depth_m", source.depth_m},
                {"height_scale_m", source.height_scale_m},
                {"uv_tile_m", source.uv_tile_m},
                {"chunk_cells", source.chunk_cells},
                {"lod_error_pixels", source.lod_error_pixels}};
    if (source.uv_origin_m != std::array<float, 2>{} || std::ranges::any_of(source.halo, [](auto const& edge) { return !edge.empty(); })) {
        result["uv_origin_m"] = source.uv_origin_m;
        result["halo"] = source.halo;
    }
    if (!source.heights.empty()) {
        std::vector<std::uint8_t> bytes(source.heights.size() * sizeof(float));
        for (std::size_t index = 0U; index < source.heights.size(); ++index) {
            auto const bits = std::bit_cast<std::uint32_t>(source.heights[index]);
            for (unsigned byte = 0U; byte < sizeof(float); ++byte) {
                bytes[index * sizeof(float) + byte] = static_cast<std::uint8_t>(bits >> (byte * 8U));
            }
        }
        result["heights_f32le"] = publish_bulk(project_root, bytes);
    }
    if (!source.cutout_cells.empty()) {
        result["cutout_cells_u8"] = publish_bulk(project_root, source.cutout_cells);
    }
    return result;
}

TerrainSource read_terrain(Json const& recipe, project::ObjectAccess const& project_root) {
    auto const version = read_unsigned(recipe.at("version"), 3U);
    if (version == 0U) {
        throw std::runtime_error("Unsupported native terrain recipe version.");
    }
    TerrainSource source{.columns = static_cast<unsigned>(read_unsigned(recipe.at("columns"), 1025U)),
                         .rows = static_cast<unsigned>(read_unsigned(recipe.at("rows"), 1025U)),
                         .width_m = read_number(recipe.at("width_m")),
                         .depth_m = read_number(recipe.at("depth_m")),
                         .height_scale_m = read_number(recipe.at("height_scale_m")),
                         .uv_tile_m = read_number(recipe.at("uv_tile_m")),
                         .heights = {},
                         .chunk_cells = version == 1U ? 1024U : static_cast<unsigned>(read_unsigned(recipe.at("chunk_cells"), 1024U)),
                         .lod_error_pixels = version == 1U ? 0.0F : read_number(recipe.at("lod_error_pixels"))};
    if (auto const halo = recipe.find("halo"); halo != recipe.end()) {
        auto const& origin = recipe.at("uv_origin_m");
        if (!halo->is_array() || halo->size() != 4 || !origin.is_array() || origin.size() != 2) {
            throw std::invalid_argument("Invalid region data.");
        }
        source.uv_origin_m = {read_number(origin.at(0)), read_number(origin.at(1))};
        for (unsigned i = 0; i < 4; ++i) {
            auto const& edge = halo->at(i);
            if (!edge.is_array() || edge.size() > 1025) {
                throw std::invalid_argument("Invalid region border size.");
            }
            for (auto const& sample : edge) {
                source.halo[i].push_back(read_number(sample));
            }
        }
    }
    validate_terrain(source);
    if (auto const data = recipe.find("heights_f32le"); data != recipe.end()) {
        source.heights.resize(static_cast<size_t>(source.columns) * source.rows);
        read_samples(project_root, *data, source.heights);
    }
    if (version == 3U) {
        source.cutout_cells = load_bulk(project_root, recipe.at("cutout_cells_u8"));
        if (source.cutout_cells.empty()) {
            throw std::runtime_error("A version-three terrain recipe requires its cell map.");
        }
    }
    validate_terrain(source);
    return source;
}

Json write_mesh(StaticMeshAsset const& asset, project::ObjectAccess const& project_root, bool recipe_only = false) {
    if (asset.canonical) {
        if (recipe_only || asset.terrain) {
            throw std::invalid_argument("A native terrain cannot include a canonical mesh.");
        }
        validate_canonical_product(asset);
    }
    auto slots = Json::array();
    for (auto const& slot : asset.slots) {
        Json authored{{"id", slot.identifier()}, {"name", slot.name}, {"material", write_optional_id(slot.material)}};
        if (!slot.source_key.empty()) {
            authored["source_key"] = slot.source_key;
        }
        slots.push_back(std::move(authored));
    }
    Json payload{{"material_slots", std::move(slots)}, {"collision", shared_collision_names.at(static_cast<unsigned>(asset.collision))}};
    if (asset.canonical) {
        auto const size = canonical_mesh_bulk_size(*asset.canonical);
        payload["canonical"] =
            encode_mesh_bulk(project_root, size, [&](std::ostream& output) { write_canonical_mesh_bulk(output, *asset.canonical); });
    }
    if (!recipe_only) {
        auto sections = Json::array();
        for (auto const& primitive : asset.primitives) {
            Json section{{"slot", asset.slots.at(primitive.slot).identifier()}};
            if (primitive.authored_outward_normals) {
                section["outward_normals"] = true;
            }
            if (primitive.cylindrical_bounds) {
                section["unit_cylinder_bounds"] = true;
            }
            sections.push_back(std::move(section));
        }
        bool          compressed = false;
        std::uint64_t raw_size = 0;
        for (auto const& primitive : asset.primitives) {
            if (primitive.mesh) {
                compressed |= primitive.mesh->vertices.size() >= 256;
                raw_size += primitive.mesh->vertices.size() * sizeof(MeshVertex) + primitive.mesh->indices.size() * sizeof(std::uint32_t);
            }
        }
        payload["geometry"] = encode_mesh_bulk(project_root, raw_size, [&](std::ostream& output) {
            payload["section_offsets"] = write_indexed_geometry(output, asset, compressed);
        });
        payload["sections"] = std::move(sections);
        payload["geometry_version"] = compressed ? mesh_bulk_version : 3U;
    }
    if (asset.weld_vertices) {
        payload["geometry_settings"] = {{"weld_vertices", true}};
    }
    if (asset.collision_padding_m != 0.0F) {
        payload["collision_settings"] = {{"bounds_padding_m", asset.collision_padding_m}};
    }
    if (asset.terrain) {
        payload["terrain"] = write_terrain(*asset.terrain, project_root);
    }
    if (auto const& paint = asset.paint) {
        Json layer{{"material", asset_id_string(paint->material)}, {"columns", paint->columns}, {"rows", paint->rows}};
        if (!paint->weights.empty()) {
            layer["weights_u8"] = publish_bulk(project_root, paint->weights);
        }
        if (paint->slope_enabled) {
            layer["slope"] = {paint->slope_low_degrees, paint->slope_high_degrees};
            if (!paint->override_weights.empty())
                layer["override_u8"] = publish_bulk(project_root, paint->override_weights);
        }
        payload["paint"] = std::move(layer);
    }
    if (!asset.paint_layers.empty()) {
        auto layers = Json::array();
        for (auto const& paint : asset.paint_layers) {
            Json layer{{"material", asset_id_string(paint.material)}, {"columns", paint.columns}, {"rows", paint.rows}};
            if (!paint.weights.empty())
                layer["weights_u8"] = publish_bulk(project_root, paint.weights);
            if (paint.slope_enabled) {
                layer["slope"] = {paint.slope_low_degrees, paint.slope_high_degrees};
                if (!paint.override_weights.empty())
                    layer["override_u8"] = publish_bulk(project_root, paint.override_weights);
            }
            layers.push_back(std::move(layer));
        }
        payload["paint_layers"] = std::move(layers);
    }
    if (auto const& modifiers = asset.paint_modifiers) {
        Json value{{"columns", modifiers->columns}, {"rows", modifiers->rows}};
        if (!modifiers->rgba.empty())
            value["rgba_u8"] = publish_bulk(project_root, modifiers->rgba);
        payload["paint_modifiers"] = std::move(value);
    }
    if (!asset.variants.empty()) {
        auto variants = Json::array();
        for (auto const& variant : asset.variants) {
            auto mappings = Json::array();
            for (auto const& binding : variant.materials) {
                mappings.push_back({{"slot", binding.slot}, {"material", asset_id_string(binding.material)}});
            }
            variants.push_back({{"name", variant.name}, {"key", variant.key}, {"materials", std::move(mappings)}});
        }
        payload["material_variants"] = std::move(variants);
    }
    return payload;
}

StaticMeshAsset read_mesh(Json const& payload, project::ObjectAccess const& project_root, bool recipe_only = false) {
    StaticMeshAsset asset;
    if (auto const entry = payload.find("collision"); entry != payload.end()) {
        asset.collision = read_enum<SharedCollision>(*entry, shared_collision_names);
    }
    if (auto const settings = payload.find("geometry_settings"); settings != payload.end()) {
        asset.weld_vertices = settings->value("weld_vertices", false);
    }
    if (auto const settings = payload.find("collision_settings"); settings != payload.end()) {
        asset.collision_padding_m = settings->value("bounds_padding_m", 0.F);
    }
    asset.slots = read_material_slots(payload);
    asset.variants = read_material_variants(payload, asset.slots);
    auto const recipe = payload.find("terrain");
    auto       source = recipe != payload.end() ? std::optional{read_terrain(*recipe, project_root)} : std::nullopt;
    if (recipe_only) {
        if (!source || asset.slots.size() != 1U) {
            throw std::invalid_argument("Local terrain requires a heightfield and one surface material slot.");
        }
    } else {
        auto const version = read_unsigned(payload.at("geometry_version"), mesh_bulk_version);
        if (version == 0U) {
            throw std::runtime_error("Unsupported native mesh geometry version.");
        }
        auto const  sections = payload.find("sections");
        auto const& section_data = read_array(sections == payload.end() ? payload.at("primitive_slots") : *sections);
        if (asset.slots.empty() || section_data.empty()) {
            throw std::runtime_error("A native mesh needs geometry and material slots.");
        }
        auto geometry = decode_mesh_bulk(project_root, payload.at("geometry"), [&](std::istream& input, std::uint64_t size) {
            return read_static_mesh_bulk(input, size, static_cast<unsigned>(version), source && !source->cutout_cells.empty());
        });
        if (geometry.size() != section_data.size()) {
            throw std::runtime_error("Native mesh geometry and section counts disagree.");
        }
        for (std::size_t index = 0U; index < geometry.size(); ++index) {
            auto const& section = section_data[index];
            if (sections == payload.end()) {
                auto const slot = static_cast<unsigned>(read_unsigned(section, asset.slots.size() - 1U));
                asset.primitives.push_back({.mesh = std::move(geometry[index]), .slot = slot});
            } else {
                auto const id = section.at("slot").get<std::string>();
                auto const slot = std::ranges::find(asset.slots, id, &MaterialSlot::identifier);
                if (slot == asset.slots.end()) {
                    throw std::runtime_error("The mesh section references an unknown slot.");
                }
                asset.primitives.push_back({.mesh = std::move(geometry[index]),
                                            .slot = static_cast<unsigned>(slot - asset.slots.begin()),
                                            .authored_outward_normals = section.value("outward_normals", false),
                                            .cylindrical_bounds = section.value("unit_cylinder_bounds", false)});
            }
        }
        if (source) {
            auto const columns = (source->columns - 2U) / source->chunk_cells + 1U;
            auto const rows = (source->rows - 2U) / source->chunk_cells + 1U;
            if (asset.slots.size() != 1U || asset.primitives.size() != static_cast<std::size_t>(columns) * rows ||
                std::ranges::any_of(asset.primitives, [](auto const& primitive) { return primitive.slot != 0U; })) {
                throw std::runtime_error("A native terrain must retain its complete chunk grid and one shared material slot.");
            }
        }
    }
    if (auto const canonical = payload.find("canonical"); canonical != payload.end()) {
        if (recipe_only || source) {
            throw std::runtime_error("A native terrain cannot include a canonical mesh.");
        }
        auto mesh = decode_mesh_bulk(project_root, *canonical, read_canonical_mesh_bulk);
        asset.canonical = std::make_shared<CanonicalMesh const>(std::move(mesh));
        validate_canonical_product(asset);
    }
    if (source) {
        rebuild_terrain_geometry(asset, std::move(*source));
    }
    if (auto const paint = payload.find("paint"); paint != payload.end()) {
        asset.paint.emplace(PaintedMeshSurface{.material = read_id(paint->at("material")),
                                               .columns = static_cast<unsigned>(read_unsigned(paint->at("columns"), 1025U)),
                                               .rows = static_cast<unsigned>(read_unsigned(paint->at("rows"), 1025U))});
        if (auto const weights = paint->find("weights_u8"); weights != paint->end()) {
            asset.paint->weights = load_bulk(project_root, *weights);
        }
        if (auto const slope = paint->find("slope"); slope != paint->end()) {
            asset.paint->slope_enabled = true;
            asset.paint->slope_low_degrees = slope->at(0).get<float>();
            asset.paint->slope_high_degrees = slope->at(1).get<float>();
            if (auto const overrides = paint->find("override_u8"); overrides != paint->end())
                asset.paint->override_weights = load_bulk(project_root, *overrides);
        }
        rebuild_painted_mesh_mask(*asset.paint, asset.terrain ? &*asset.terrain : nullptr);
    }
    if (auto const layers = payload.find("paint_layers"); layers != payload.end()) {
        for (auto const& layer : read_array(*layers)) {
            PaintedMeshSurface paint{.material = read_id(layer.at("material")),
                                     .columns = static_cast<unsigned>(read_unsigned(layer.at("columns"), 1025U)),
                                     .rows = static_cast<unsigned>(read_unsigned(layer.at("rows"), 1025U))};
            if (auto const weights = layer.find("weights_u8"); weights != layer.end())
                paint.weights = load_bulk(project_root, *weights);
            if (auto const slope = layer.find("slope"); slope != layer.end()) {
                paint.slope_enabled = true;
                paint.slope_low_degrees = slope->at(0).get<float>();
                paint.slope_high_degrees = slope->at(1).get<float>();
                if (auto const overrides = layer.find("override_u8"); overrides != layer.end())
                    paint.override_weights = load_bulk(project_root, *overrides);
            }
            rebuild_painted_mesh_mask(paint, asset.terrain ? &*asset.terrain : nullptr);
            asset.paint_layers.push_back(std::move(paint));
        }
    }
    if (auto const value = payload.find("paint_modifiers"); value != payload.end()) {
        PaintedMeshModifiers modifiers{.columns = static_cast<unsigned>(read_unsigned(value->at("columns"), 1025U)),
                                       .rows = static_cast<unsigned>(read_unsigned(value->at("rows"), 1025U))};
        if (auto const rgba = value->find("rgba_u8"); rgba != value->end())
            modifiers.rgba = load_bulk(project_root, *rgba);
        rebuild_painted_mesh_modifiers(modifiers);
        asset.paint_modifiers = std::move(modifiers);
    }
    return asset;
}

Json write_image_based_environment(ImageBasedEnvironment const& environment, project::ObjectAccess const& root) {
    validate_image_based_environment(environment);
    Json result{{"version", 1U},
                {"source_face_size", environment.source_face_size},
                {"irradiance_coefficients", Json::array()},
                {"radiance_mips", Json::array()}};
    for (auto const value : environment.irradiance) {
        result["irradiance_coefficients"].push_back({value.x, value.y, value.z});
    }
    for (auto const& image : environment.radiance_mips) {
        std::vector<std::uint8_t> bytes(image.pixels.size() * sizeof(float));
        for (std::size_t index = 0; index < image.pixels.size(); ++index) {
            auto const bits = std::bit_cast<std::uint32_t>(image.pixels[index]);
            for (unsigned byte = 0; byte < 4; ++byte) {
                bytes[index * 4U + byte] = static_cast<std::uint8_t>(bits >> (8U * byte));
            }
        }
        result["radiance_mips"].push_back({{"width", image.width}, {"height", image.height}, {"rgba_f32le", publish_bulk(root, bytes)}});
    }
    return result;
}

std::shared_ptr<ImageBasedEnvironment const> read_image_based_environment(Json const& value, project::ObjectAccess const& root) {
    if (read_unsigned(value.at("version"), 1U) != 1U) {
        throw std::runtime_error("Unsupported native image-based lighting layout.");
    }
    auto result = std::make_shared<ImageBasedEnvironment>();
    result->source_face_size = static_cast<unsigned>(read_unsigned(value.at("source_face_size"), 4096U));
    auto const& rows = value.at("irradiance_coefficients");
    if (!rows.is_array() || rows.size() != 9 ||
        std::ranges::any_of(rows, [](auto const& row) { return !row.is_array() || row.size() != 3; })) {
        throw std::runtime_error("Native image-based irradiance needs exactly nine RGB coefficients.");
    }
    auto const coefficients = rows.get<std::array<std::array<float, 3>, 9>>();
    for (std::size_t index = 0; index < coefficients.size(); ++index) {
        result->irradiance[index] = {coefficients[index][0], coefficients[index][1], coefficients[index][2]};
    }
    auto const& mips = read_array(value.at("radiance_mips"));
    if (!std::has_single_bit(result->source_face_size) || mips.empty() ||
        mips.size() > static_cast<std::size_t>(std::bit_width(result->source_face_size))) {
        throw std::runtime_error("Invalid native image-based roughness mip chain.");
    }
    for (std::size_t mip = 0; mip < mips.size(); ++mip) {
        auto const&    entry = mips[mip];
        unsigned const face = result->source_face_size >> mip;
        unsigned const width = static_cast<unsigned>(read_unsigned(entry.at("width"), 16384U));
        unsigned const height = static_cast<unsigned>(read_unsigned(entry.at("height"), 16384U));
        if (width != 4U * face || height != 2U * face) {
            throw std::runtime_error("Native environment mip dimensions disagree with the source face size.");
        }
        auto const        samples = std::size_t(width) * height * 4U;
        core::LinearImage image{.width = width, .height = height, .pixels = std::vector<float>(samples)};
        read_samples(root, entry.at("rgba_f32le"), image.pixels);
        result->radiance_mips.push_back(std::move(image));
    }
    validate_image_based_environment(*result);
    return result;
}

Json write_medium_samples(std::span<float const> samples, project::ObjectAccess const& root) {
    std::vector<std::uint8_t> bytes(samples.size_bytes());
    for (std::size_t sample = 0; sample < samples.size(); ++sample) {
        auto const bits = std::bit_cast<std::uint32_t>(samples[sample]);
        for (unsigned byte = 0; byte < 4; ++byte) {
            bytes[sample * 4U + byte] = static_cast<std::uint8_t>(bits >> (8U * byte));
        }
    }
    return publish_bulk(root, bytes);
}

void read_medium_samples(Json const& reference, project::ObjectAccess const& root, std::span<float> samples) {
    if (samples.empty() || (root.read && read_unsigned(reference.at("bytes")) != samples.size_bytes())) {
        throw std::invalid_argument("Native medium dimensions disagree with sample storage.");
    }
    read_samples(root, reference, samples);
}

std::shared_ptr<AbsorptionSpectrum const> read_absorption(Json const& data, project::ObjectAccess const& root) {
    AbsorptionSpectrum::Samples samples;
    read_medium_samples(data, root, samples);
    return std::make_shared<AbsorptionSpectrum const>(samples);
}

Json write_density(DensityField const& field, project::ObjectAccess const& root) {
    validate_density_field(field);
    auto matrix = Json::array();
    for (auto const& row : field.local_to_unit.m) {
        matrix.push_back({row[0], row[1], row[2]});
    }
    return {{"dimensions", field.grid->dimensions()},
            {"local_to_unit", std::move(matrix)},
            {"density_f32le", write_medium_samples(field.grid->density(), root)}};
}

std::shared_ptr<DensityField const> read_density(Json const& data, project::ObjectAccess const& root) {
    auto const& dimensions = read_array(data.at("dimensions"));
    auto const& matrix = read_array(data.at("local_to_unit"));
    if (dimensions.size() != 3 || matrix.size() != 4) {
        throw std::invalid_argument("Invalid native density field dimensions or transform.");
    }
    DensityGrid::Extent extent{};
    std::size_t         count = 1;
    for (unsigned axis = 0; axis < 3; ++axis) {
        extent[axis] = static_cast<unsigned>(read_unsigned(dimensions.at(axis), DensityGrid::max_axis));
        count *= extent[axis];
    }
    DirectX::XMFLOAT4X4 transform{};
    transform._44 = 1;
    for (unsigned row = 0; row < 4; ++row) {
        auto const& values = read_array(matrix.at(row));
        if (values.size() != 3) {
            throw std::invalid_argument("Invalid native density field transform.");
        }
        for (unsigned axis = 0; axis < 3; ++axis) {
            transform.m[row][axis] = read_number(values.at(axis));
        }
    }
    std::vector<float> density(count);
    read_medium_samples(data.at("density_f32le"), root, density);
    auto field =
        std::make_shared<DensityField const>(DensityField{std::make_shared<DensityGrid const>(extent, std::move(density)), transform});
    validate_density_field(*field);
    return field;
}

AssetPayload read_payload(Json const& payload, NativeAssetMetadata const& metadata, project::ObjectAccess const& root) {
    switch (metadata.kind) {
        case AssetKind::StaticMesh:
            return read_mesh(payload, root);
        case AssetKind::Terrain:
            return read_mesh(payload, root, !payload.contains("geometry"));
        case AssetKind::Material: {
            MaterialMask present;
            if (payload.value("shading_model", std::string("pbr")) != "pbr") {
                throw std::runtime_error("Unknown shading model.");
            }
            auto material = read_material(payload.at("parameters"), present);
            if (auto const inside = payload.find("inside_sigma_a_f32le"); inside != payload.end()) {
                material.surface.medium_inside_spectrum = read_absorption(*inside, root);
            }
            if (auto const outside = payload.find("outside_sigma_a_f32le"); outside != payload.end()) {
                material.surface.medium_outside_spectrum = read_absorption(*outside, root);
            }
            if (auto const inside = payload.find("inside_density"); inside != payload.end()) {
                material.surface.medium_inside_density = read_density(*inside, root);
            }
            if (auto const outside = payload.find("outside_density"); outside != payload.end()) {
                material.surface.medium_outside_density = read_density(*outside, root);
            }
            return material;
        }
        case AssetKind::MaterialInstance: {
            MaterialMask present;
            auto         overrides = read_material(payload.at("overrides"), present);
            return MaterialInstanceAsset{.parent = read_id(payload.at("parent")), .overrides = std::move(overrides), .overridden = present};
        }
        case AssetKind::Texture2D: {
            auto       encoded = load_bulk(root, payload.at("image"));
            auto const extent = metadata.texture_extent;
            if (extent.width != 0U) {
                auto const actual = platform::texture_image_dimensions(encoded);
                if (extent != TextureExtent{.width = actual.width, .height = actual.height}) {
                    throw std::runtime_error("Texture extent does not match native image data.");
                }
            }
            auto texture = Texture2DAsset{
                .image = std::make_shared<ImageAsset const>(ImageAsset{std::move(encoded)}),
                .color_space = read_enum<TextureColorSpace>(payload.at("color_space"), color_spaces),
                .compression = *metadata.texture_compression,
                .generate_mips = payload.at("generate_mips").get<bool>(),
                .max_dimension =
                    payload.contains("max_dimension") ? static_cast<unsigned>(read_unsigned(payload.at("max_dimension"), 16384U)) : 0U,
                .extent = extent,
                .group = payload.contains("texture_group") ? read_enum<TextureGroup>(payload.at("texture_group"), texture_groups)
                                                           : TextureGroup::Unused,
                .compression_override = payload.value("compression_override", *metadata.texture_compression != TextureCompression::None)};
            if (auto const it = payload.find("normal_selection"); it != payload.end()) {
                auto const error = [](Json const& entry) {
                    return NormalProductError{entry.at("worst_degrees").get<double>(), read_unsigned(entry.at("sign_changes"))};
                };
                texture.normal_selection = NormalSelection{.limit_degrees = it->at("limit_degrees").get<double>(),
                                                           .bc5 = error(it->at("bc5")),
                                                           .bc7 = error(it->at("bc7")),
                                                           .xyz_bytes = read_unsigned(it->at("xyz_bytes")),
                                                           .block_bytes = read_unsigned(it->at("block_bytes")),
                                                           .negative_source = it->at("negative_source").get<bool>()};
                if (texture.compression_override || !normal_selection_exclusion(texture).empty() ||
                    texture.normal_selection->choose() != texture.compression) {
                    throw std::runtime_error("Invalid measured normal selection.");
                }
            }
            return texture;
        }
        case AssetKind::EnvironmentTexture: {
            if (auto const recipe = payload.find("sky"); recipe != payload.end()) {
                if (payload.contains("image") || payload.contains("image_based")) {
                    throw std::runtime_error("A procedural sky cannot also contain image data.");
                }
                return EnvironmentTextureAsset{.encoded = {}, .sky = scene::native_graph_json::read_sky(*recipe)};
            }
            EnvironmentTextureAsset result{.encoded = load_bulk(root, payload.at("image"))};
            if (auto const image_based = payload.find("image_based"); image_based != payload.end()) {
                result.image_based = read_image_based_environment(*image_based, root);
            }
            return result;
        }
        case AssetKind::Scene: {
            auto graph = scene::SceneDocument{scene::native_graph_json::decode(payload.at("graph"), root)};
            scene::native_graph_json::decode_scene_settings(payload.at("settings"), graph);
            scene::validate_active_components(graph);
            scene::validate_scene_foliage(graph);
            return SceneAsset{.graph = std::move(graph)};
        }
        case AssetKind::AnimationSet:
            return decode_animation_asset(payload);
    }
    throw std::runtime_error("Unknown native asset kind.");
}

Json write_environment(EnvironmentTextureAsset const& asset, project::ObjectAccess const& project_root) {
    if (asset.sky) {
        if (asset.image_based || !asset.encoded.empty())
            throw std::invalid_argument("A procedural sky cannot also contain image data.");
        return {{"sky", scene::native_graph_json::write_sky(*asset.sky)}};
    }
    Json result{{"image", publish_bulk(project_root, asset.encoded)}};
    if (asset.image_based) {
        result["image_based"] = write_image_based_environment(*asset.image_based, project_root);
    }
    return result;
}

Json write_payload(AssetPayload const& payload, project::ObjectAccess const& project_root) {
    return std::visit(
        [&]<class T>(T const& asset) -> Json {
            if constexpr (std::is_same_v<T, StaticMeshAsset>) {
                return write_mesh(asset, project_root, asset.terrain.has_value());
            } else if constexpr (std::is_same_v<T, MaterialAsset>) {
                if (asset.shading_model != ShadingModel::PhysicallyBased) {
                    throw std::runtime_error("Unknown shading model.");
                }
                Json result{{"shading_model", "pbr"}, {"parameters", write_material(asset, all_material_properties, false)}};
                if (asset.surface.medium_inside_spectrum) {
                    result["inside_sigma_a_f32le"] =
                        write_medium_samples(asset.surface.medium_inside_spectrum->coefficients(), project_root);
                }
                if (asset.surface.medium_outside_spectrum) {
                    result["outside_sigma_a_f32le"] =
                        write_medium_samples(asset.surface.medium_outside_spectrum->coefficients(), project_root);
                }
                if (asset.surface.medium_inside_density) {
                    result["inside_density"] = write_density(*asset.surface.medium_inside_density, project_root);
                }
                if (asset.surface.medium_outside_density) {
                    result["outside_density"] = write_density(*asset.surface.medium_outside_density, project_root);
                }
                return result;
            } else if constexpr (std::is_same_v<T, MaterialInstanceAsset>) {
                return {{"parent", asset_id_string(asset.parent)}, {"overrides", write_material(asset.overrides, asset.overridden, true)}};
            } else if constexpr (std::is_same_v<T, Texture2DAsset>) {
                if (!asset.image) {
                    throw std::runtime_error("A native texture needs an image.");
                }
                auto const extent = platform::texture_image_dimensions(asset.image->bytes());
                Json       result = {{"color_space", color_spaces.at(static_cast<std::size_t>(asset.color_space))},
                                     {"compression", compressions.at(static_cast<std::size_t>(asset.compression))},
                                     {"extent", Json::array({extent.width, extent.height})},
                                     {"generate_mips", asset.generate_mips},
                                     {"max_dimension", asset.max_dimension},
                                     {"texture_group", texture_groups.at(static_cast<size_t>(asset.group))},
                                     {"compression_override", asset.compression_override},
                                     {"image", publish_bulk(project_root, asset.image->bytes())}};
                if (asset.normal_selection) {
                    auto const& review = *asset.normal_selection;
                    auto const  error = [](NormalProductError const& e) {
                        return Json{{"worst_degrees", e.worst_degrees}, {"sign_changes", e.sign_changes}};
                    };
                    result["normal_selection"] = {{"limit_degrees", review.limit_degrees},
                                                  {"bc5", error(review.bc5)},
                                                  {"bc7", error(review.bc7)},
                                                  {"xyz_bytes", review.xyz_bytes},
                                                  {"block_bytes", review.block_bytes},
                                                  {"negative_source", review.negative_source}};
                }
                return result;
            } else if constexpr (std::is_same_v<T, EnvironmentTextureAsset>) {
                return write_environment(asset, project_root);
            } else if constexpr (std::is_same_v<T, SceneAsset>) {
                scene::validate_active_components(asset.graph);
                scene::validate_scene_foliage(asset.graph);
                return {{"graph", scene::native_graph_json::encode(asset.graph, project_root)},
                        {"settings", scene::native_graph_json::encode_scene_settings(asset.graph)}};
            } else if constexpr (std::is_same_v<T, AnimationSetAsset>) {
                return encode_animation_asset(asset);
            }
        },
        payload);
}

AssetRecord make_record(NativeAssetMetadata metadata, AssetPayload payload, project::ObjectAccess const& project_root) {
    return {
        .id = metadata.id,
        .name = std::move(metadata.name),
        .folder = {},
        .source = metadata.source.empty() ? metadata.source : (project_root.root / metadata.source).lexically_normal(),
        .source_key = std::move(metadata.source_key),
        .revision = metadata.revision,
        .payload = std::make_shared<AssetPayload const>(std::move(payload)),
        .import_provenance = std::move(metadata.import_provenance),
    };
}
} // namespace

Json material_import_parameters(MaterialAsset const& material) { return write_material(material, all_material_properties, true, true); }

MaterialAsset read_import_parameters(Json const& parameters) {
    auto normalized = parameters;
    for (auto& value : normalized) {
        if (value.is_object() && value.contains("metallic_roughness") && value.at("metallic_roughness").is_null()) {
            value.erase("metallic_roughness");
        }
    }
    MaterialMask present{};
    return read_material(normalized, present);
}

std::shared_ptr<MeshAsset const> load_mesh_section(project::ObjectReader const& reader, std::string const& manifest, std::size_t section) {
    auto const  document = Json::parse(reader.text(manifest));
    auto const& payload = document.at("payload");
    auto const& offsets = read_array(payload.at("section_offsets"));
    auto const& geometry = payload.at("geometry");
    auto const  size = read_unsigned(geometry.at("bytes"), UINT32_MAX);
    if (offsets.size() != read_array(payload.at("sections")).size() + 1 || section >= offsets.size() - 1 ||
        read_unsigned(offsets.front()) != 4 || read_unsigned(offsets.back()) != size)
        throw std::runtime_error("Invalid geometry section index.");
    auto const start = read_unsigned(offsets[section], size);
    auto const end = read_unsigned(offsets[section + 1], size);
    if (start >= end)
        throw std::runtime_error("Invalid geometry section extent.");
    auto input = project::open_object_range(reader, geometry.at("sha256").get<std::string>(), start, end - start);
    return decode_mesh_section(*input, end - start, static_cast<unsigned>(read_unsigned(payload.at("geometry_version"), mesh_bulk_version)),
                               payload.contains("terrain") && payload.at("terrain").contains("cutout_cells_u8"));
}

std::string hash_asset_bytes(std::span<std::uint8_t const> bytes) { return digest(bytes); }

document_json::Json encode_local_terrain(StaticMeshAsset const& terrain, project::ObjectAccess const& project_root) {
    return write_mesh(terrain, project_root, true);
}

std::shared_ptr<StaticMeshAsset const> decode_local_terrain(document_json::Json const& payload, project::ObjectAccess const& project_root) {
    return std::make_shared<StaticMeshAsset const>(read_mesh(payload, project_root, true));
}

std::vector<AssetId> terrain_data_references(StaticMeshAsset const& asset) {
    std::vector<AssetId> dependencies;
    for (auto const& slot : asset.slots) {
        if (slot.material) {
            dependencies.push_back(slot.material);
        }
    }
    if (asset.paint) {
        dependencies.push_back(asset.paint->material);
    }
    for (auto const& paint : asset.paint_layers) {
        dependencies.push_back(paint.material);
    }
    for (auto const& variant : asset.variants) {
        for (auto const& binding : variant.materials) {
            dependencies.push_back(binding.material);
        }
    }
    return dependencies;
}

std::vector<AssetId> inspect_local_terrain(document_json::Json const& payload) {
    NativeAssetMetadata metadata{};
    metadata.kind = AssetKind::Terrain;
    inspect_dependencies(metadata, payload);
    std::erase(metadata.dependencies, AssetId{});
    return std::move(metadata.dependencies);
}

std::filesystem::path native_asset_filename(std::string_view const name, AssetKind const kind) {
    using namespace project::native_files;
    auto filename = utf8_path(name).native();
    std::ranges::replace_if(filename, invalid_filename_character, L'_');
    while (filename.ends_with(L'.') || filename.ends_with(L' ')) {
        filename.pop_back();
    }
    if (filename.empty()) {
        throw std::invalid_argument("The asset name must contain a valid filename character.");
    }
    if (reserved_filename(filename)) {
        static_cast<void>(filename.insert(filename.begin(), L'_'));
    }
    filename.append(native_asset_extension(kind));
    return filename;
}

NativeAssetMetadata inspect_native_asset(std::string_view json, std::string* summary) {
    auto document = Json::parse(json);
    auto metadata = read_metadata(document);
    inspect_dependencies(metadata, read_object(document.at("payload")));
    if (summary) {
        auto& payload = document["payload"];
        if (metadata.kind == AssetKind::Texture2D) {
            Json reduced{{"compression", payload.at("compression")}};
            if (payload.contains("extent"))
                reduced["extent"] = payload.at("extent");
            payload = std::move(reduced);
        } else {
            document.erase("payload");
        }
        document["kind"] = asset_kinds.at(static_cast<size_t>(metadata.kind));
        document["slots"] = metadata.mesh_slots;
        auto& refs = document["refs"] = Json::array();
        for (auto const& ref : metadata.slot_references)
            refs.push_back({asset_id_string(ref.mesh), ref.slot, ref.entity, asset_id_string(ref.material)});
        auto& deps = document["deps"] = Json::array();
        for (auto id : metadata.dependencies)
            deps.push_back(asset_id_string(id));
        *summary = document.dump();
    }
    return metadata;
}

NativeAssetMetadata read_asset_summary(std::string_view text) {
    auto const doc = Json::parse(text);
    auto       metadata = read_metadata(doc);
    metadata.mesh_slots = doc.at("slots").get<std::vector<std::string>>();
    for (auto const& ref : doc.at("refs"))
        metadata.slot_references.push_back(
            {read_id(ref.at(0)), ref.at(1).get<std::string>(), read_unsigned(ref.at(2)), read_id(ref.at(3))});
    for (auto const& id : doc.at("deps"))
        metadata.dependencies.push_back(read_id(id));
    return metadata;
}

void bind_import_snapshot(ImportSnapshot& snapshot, project::ObjectAccess const& access) {
    snapshot.visit = [read = access.read](SnapshotFile const& file, ImportSnapshot::Consumer const& consume) {
        if (!file.size) {
            consume({});
            return;
        }
        if (!read)
            throw std::runtime_error("Source snapshot needs its project catalog.");
        auto bytes = read(file.fingerprint, file.size);
        consume(bytes);
    };
}

AssetRecord decode_native_asset(std::string_view json, project::ObjectAccess const& project_root) {
    auto const document = Json::parse(json);
    auto       metadata = read_metadata(document);
    if (metadata.import_provenance && !metadata.import_provenance->snapshot.files.empty())
        bind_import_snapshot(metadata.import_provenance->snapshot, project_root);
    auto payload = read_payload(document.at("payload"), metadata, project_root);
    return make_record(std::move(metadata), std::move(payload), project_root);
}

std::string encode_native_asset(AssetRecord const& record, project::ObjectAccess const& project_root) {
    if (!record.id || !record.has_payload() || record.revision == 0U) {
        throw std::invalid_argument("Invalid native asset record identity.");
    }
    if (record.kind() == AssetKind::StaticMesh) {
        check_mesh_definition(record.import_provenance, record.get<StaticMeshAsset>()->canonical != nullptr);
    }
    Json document{
        {"schema_version", schema_version},
        {"id", asset_id_string(record.id)},
        {"kind", asset_kinds.at(static_cast<std::size_t>(record.kind()))},
        {"name", record.name},
        {"revision", record.revision},
    };
    if (!record.source.empty()) {
        auto const  relative = record.source.lexically_relative(project_root.root);
        auto const& source_path = relative.empty() || *relative.begin() == L".." ? record.source : relative;
        document["source"] = {{"path", path_string(source_path)}, {"object", record.source_key}};
        if (auto const& provenance = record.import_provenance) {
            auto& source = document["source"];
            source["group"] = asset_id_string(provenance->group);
            source["importer"] = provenance->importer;
            source["importer_version"] = provenance->importer_version;
            source["fingerprint"] = provenance->fingerprint;
            source["original_path"] = path_string(provenance->original_source);
            source["options"] = {{"source_mode", import_source_modes.at(static_cast<std::size_t>(provenance->mode))},
                                 {"allow_index_matches", provenance->allow_index_matches},
                                 {"allow_missing_textures", provenance->allow_missing_textures}};
            for (auto const& file : provenance->inputs)
                source["inputs"].push_back({{"path", path_string(file.path)}, {"sha256", file.fingerprint}, {"bytes", file.size}});
            if (!provenance->snapshot.files.empty() && provenance->snapshot.primary != record.source.filename())
                source["snapshot_primary"] = path_string(provenance->snapshot.primary);
            for (auto const& file : provenance->snapshot.files) {
                if (file.size && project_root.write && !(project_root.retain && project_root.retain(file.fingerprint, file.size))) {
                    provenance->snapshot.visit(file, [&](auto bytes) {
                        if (bytes.size() != file.size)
                            throw std::runtime_error("Source snapshot size changed.");
                        project_root.write(file.fingerprint, bytes);
                    });
                }
                source["snapshot"].push_back({{"path", path_string(file.path)}, {"sha256", file.fingerprint}, {"bytes", file.size}});
            }
            if (!provenance->import_state.empty()) {
                source["import_state"] = provenance->import_state;
            }
            if (!provenance->imported_graph.empty()) {
                source["imported_graph"] = provenance->imported_graph;
            }
        }
    }
    static_cast<void>(read_metadata(document));
    document["payload"] = write_payload(*record.payload_data(), project_root);
    return document.dump(2) + '\n';
}
} // namespace tajs::assets
