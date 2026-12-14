#include "engine/assets/native_asset_codec.h"
#include "engine/assets/density_grid.h"
#include "engine/assets/absorption_spectrum.h"

#include "engine/platform/native_file_transaction.h"

#include "engine/platform/atomic_file.h"
#include "engine/platform/image.h"
#include "engine/assets/material_edit.h"
#include "engine/assets/animation_codec.h"
#include "engine/entity_graph/native_graph_json.h"

#include <nlohmann/json.hpp>
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <mutex>
#include <bit>
#include <fstream>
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
constexpr std::uint64_t                    mesh_bulk_version = 4U;
constexpr std::size_t                      first_texture = static_cast<std::size_t>(MaterialProperty::BaseColorTexture);
constexpr auto                             all_material_properties = ~MaterialMask{};
constexpr std::array<std::string_view, 8U> asset_kinds{"static_mesh",         "material", "material_instance", "texture_2d",
                                                       "environment_texture", "scene",    "animation_set",     "terrain"};
constexpr std::array<std::string_view, 3U> color_spaces{"automatic", "srgb", "linear"};
constexpr std::array<std::string_view, 5U> compressions{"none", "bc1", "bc3", "bc5", "bc7"};
constexpr std::array<std::string_view, 3U> addresses{"repeat", "clamp", "mirror"};
constexpr std::array<std::string_view, 2U> texture_filters{"linear", "nearest"};
constexpr std::array<std::string_view, 3U> mip_filters{"linear", "nearest", "none"};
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
                                 .allow_missing_textures = options.value("allow_missing_textures", false)};
            auto const is_hash = [](std::string_view const value) {
                return value.size() == 64U && value.find_first_not_of(hex_digits) == std::string_view::npos;
            };
            if (provenance.importer_version == 0U || provenance.importer.empty() || provenance.original_source.empty() ||
                (!provenance.fingerprint.empty() && !is_hash(provenance.fingerprint)) ||
                (!provenance.imported_graph.empty() && !is_hash(provenance.imported_graph))) {
                throw std::runtime_error("Invalid native asset import provenance.");
            }
            metadata.import_provenance = std::move(provenance);
        }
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
    if (bytes.size() > (std::numeric_limits<ULONG>::max)()) {
        throw std::length_error("Native asset bulk exceeds the supported size.");
    }
    if (sha256.handle == nullptr || BCryptHash(sha256.handle, nullptr, 0U, const_cast<PUCHAR>(bytes.data()),
                                               static_cast<ULONG>(bytes.size()), hash.data(), static_cast<ULONG>(hash.size())) < 0) {
        throw std::runtime_error("Could not hash native asset bulk.");
    }
    std::string result;
    result.reserve(hash.size() * 2U);
    for (unsigned const byte : hash) {
        result.push_back(hex_digits[byte >> 4U]);
        result.push_back(hex_digits[byte & 15U]);
    }
    return result;
}

std::optional<DWORD> attributes(std::filesystem::path const& path) {
    if (auto const result = GetFileAttributesW(path.c_str()); result != INVALID_FILE_ATTRIBUTES) {
        if ((result & FILE_ATTRIBUTE_REPARSE_POINT) != 0U) {
            throw std::runtime_error("Native asset bulk cannot use a filesystem link or junction.");
        }
        return result;
    }
    auto const error = GetLastError();
    if (error == static_cast<DWORD>(ERROR_FILE_NOT_FOUND) || error == static_cast<DWORD>(ERROR_PATH_NOT_FOUND)) {
        return std::nullopt;
    }
    throw std::filesystem::filesystem_error("Could not check native asset bulk", path,
                                            std::error_code(static_cast<int>(error), std::system_category()));
}

std::filesystem::path bulk_path(std::filesystem::path const& project_root, std::string_view const hash, bool create_directory) {
    if (project_root.empty() || hash.size() != 64U || hash.find_first_not_of(hex_digits) != std::string_view::npos) {
        throw std::runtime_error("Invalid native asset bulk location or digest.");
    }
    auto const directory = project_root / project::native_files::native_bulk_directory_name;
    auto       type = attributes(directory);
    if (!type.has_value() && create_directory) {
        static_cast<void>(std::filesystem::create_directory(directory));
        type = attributes(directory);
    }
    if (!type.has_value() || (*type & FILE_ATTRIBUTE_DIRECTORY) == 0U) {
        throw std::runtime_error("The project native asset bulk directory is missing or invalid.");
    }
    return directory / (std::string(hash) + ".bin");
}

std::vector<std::uint8_t> load_bulk(std::filesystem::path const& project_root, Json const& reference) {
    if (project_root.empty()) {
        auto const& encoded = reference.at("inline").get_ref<std::string const&>();
        if (encoded.size() % 2U != 0U || encoded.find_first_not_of(hex_digits) != std::string::npos) {
            throw std::invalid_argument("Invalid in-memory terrain data.");
        }
        std::vector<std::uint8_t> bytes(encoded.size() / 2U);
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            bytes[i] = static_cast<std::uint8_t>(hex_digits.find(encoded[i * 2U]) * 16U + hex_digits.find(encoded[i * 2U + 1U]));
        }
        return bytes;
    }
    auto const hash = reference.at("sha256").get<std::string>();
    auto const size = read_unsigned(reference.at("bytes"), (std::numeric_limits<ULONG>::max)());
    auto const path = bulk_path(project_root, hash, false);
    if (auto const type = attributes(path); !type.has_value() || (*type & FILE_ATTRIBUTE_DIRECTORY) != 0U || size == 0U) {
        throw std::runtime_error("Missing or invalid native asset bulk '" + hash + "'.");
    }
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (input.fail() || input.tellg() != static_cast<std::streamoff>(size) || input.seekg(0).fail()) {
        throw std::runtime_error("Native asset bulk has the wrong size '" + hash + "'.");
    }
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(size));
    if (input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(size)).fail() ||
        input.peek() != std::char_traits<char>::eof() || input.bad() || digest(bytes) != hash) {
        throw std::runtime_error("Native asset bulk is damaged '" + hash + "'.");
    }
    return bytes;
}

bool matching_bulk(std::filesystem::path const& path, std::span<std::uint8_t const> bytes) {
    std::ifstream source(path, std::ios::binary | std::ios::ate);
    if (source.fail() || source.tellg() != static_cast<std::streamoff>(bytes.size()) || source.seekg(0).fail()) {
        return false;
    }
    std::array<std::uint8_t, 64U * 1024U> buffer{};
    while (!bytes.empty()) {
        auto const count = (std::min)(bytes.size(), buffer.size());
        if (source.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(count)).fail() ||
            !std::ranges::equal(std::span(buffer).first(count), bytes.first(count))) {
            return false;
        }
        bytes = bytes.subspan(count);
    }
    return source.peek() == std::char_traits<char>::eof() && !source.bad();
}

Json publish_bulk(std::filesystem::path const& project_root, std::span<std::uint8_t const> bytes) {
    if (bytes.empty()) {
        throw std::runtime_error("A native asset bulk payload cannot be empty.");
    }
    if (project_root.empty()) {
        std::string inline_data;
        inline_data.reserve(bytes.size() * 2U);
        for (auto const byte : bytes) {
            inline_data.push_back(hex_digits[byte >> 4U]);
            inline_data.push_back(hex_digits[byte & 15U]);
        }
        return {{"inline", std::move(inline_data)}};
    }
    auto const hash = digest(bytes);
    // Different descriptors can reference identical bytes. Serialize the
    // existence check and publication for a digest, including first creation.
    static std::array<std::mutex, 256> locks;
    std::lock_guard                    guard(locks[std::hash<std::string_view>{}(hash) % locks.size()]);
    auto const                         path = bulk_path(project_root, hash, true);
    if (auto const type = attributes(path)) {
        if ((*type & FILE_ATTRIBUTE_DIRECTORY) != 0U || !matching_bulk(path, bytes)) {
            throw std::runtime_error("Existing native asset bulk is damaged '" + hash + "'.");
        }
    } else {
        platform::write_atomic_file(path, [&](std::ostream& output) {
            static_cast<void>(output.write(reinterpret_cast<char const*>(bytes.data()), static_cast<std::streamsize>(bytes.size())));
        });
    }
    return {{"sha256", hash}, {"bytes", bytes.size()}};
}

Json write_binding(AssetTextureBinding const& binding) {
    if (!binding.texture) {
        return nullptr;
    }
    Json result{{"texture", asset_id_string(binding.texture)},
                {"texcoord", binding.texcoord},
                {"address_u", addresses.at(static_cast<std::size_t>(binding.address_u))},
                {"address_v", addresses.at(static_cast<std::size_t>(binding.address_v))}};
    if (binding.transform != TextureTransform{}) {
        result["transform"] = {
            {"offset", binding.transform.offset}, {"scale", binding.transform.scale}, {"rotation", binding.transform.rotation}};
    }
    if (binding.sampling != TextureSampling{}) {
        result["sampling"] = {{"minification", texture_filters.at(static_cast<std::size_t>(binding.sampling.minification))},
                              {"magnification", texture_filters.at(static_cast<std::size_t>(binding.sampling.magnification))},
                              {"mipmaps", mip_filters.at(static_cast<std::size_t>(binding.sampling.mipmaps))}};
    }
    return result;
}

AssetTextureBinding read_binding(Json const& serialized) {
    if (serialized.is_null()) {
        return {};
    }
    AssetTextureBinding binding{.texture = read_id(serialized.at("texture")),
                                .texcoord = static_cast<unsigned>(read_unsigned(serialized.at("texcoord"), 1U)),
                                .address_u = read_enum<TextureAddress>(serialized.at("address_u"), addresses),
                                .address_v = read_enum<TextureAddress>(serialized.at("address_v"), addresses)};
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
    return binding;
}

Json write_material(MaterialAsset const& asset, MaterialMask const& active, bool const include_cleared_bindings) {
    auto result = Json::object();
    for (std::size_t index = 0U; index < material_properties.size(); ++index) {
        if (!active.test(index)) {
            continue;
        }
        auto const property = static_cast<MaterialProperty>(index);
        auto const key = material_properties[index].name;
        if (is_material_texture(property)) {
            if (auto const& binding = asset.textures[index - first_texture]; binding.texture || include_cleared_bindings) {
                result[key] = write_binding(binding);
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
                result.textures[index - first_texture] = read_binding(value);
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

Json write_terrain(TerrainSource const& source, std::filesystem::path const& project_root) {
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

TerrainSource read_terrain(Json const& recipe, std::filesystem::path const& project_root) {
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
        auto const bytes = load_bulk(project_root, *data);
        auto const count = static_cast<std::size_t>(source.columns) * source.rows;
        if (bytes.size() != count * sizeof(float)) {
            throw std::runtime_error("Native terrain height samples and grid dimensions disagree.");
        }
        source.heights.resize(count);
        for (std::size_t index = 0U; index < count; ++index) {
            std::uint32_t bits = 0U;
            for (unsigned byte = 0U; byte < sizeof(float); ++byte) {
                bits |= static_cast<std::uint32_t>(bytes[index * sizeof(float) + byte]) << (byte * 8U);
            }
            source.heights[index] = std::bit_cast<float>(bits);
        }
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

Json write_mesh(StaticMeshAsset const& asset, std::filesystem::path const& project_root, bool recipe_only = false) {
    auto slots = Json::array();
    for (auto const& slot : asset.slots) {
        Json authored{{"id", slot.identifier()}, {"name", slot.name}, {"material", write_optional_id(slot.material)}};
        if (!slot.source_key.empty()) {
            authored["source_key"] = slot.source_key;
        }
        slots.push_back(std::move(authored));
    }
    Json payload{{"material_slots", std::move(slots)}, {"collision", shared_collision_names.at(static_cast<unsigned>(asset.collision))}};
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
        std::ostringstream output(std::ios::binary);
        bool const         compressed = std::ranges::any_of(
            asset.primitives, [](auto const& primitive) { return primitive.mesh && primitive.mesh->vertices.size() >= 256; });
        write_static_mesh_bulk(output, asset, compressed);
        auto const geometry = output.view();
        payload["sections"] = std::move(sections);
        payload["geometry_version"] = compressed ? mesh_bulk_version : 3U;
        payload["geometry"] = publish_bulk(project_root, {reinterpret_cast<std::uint8_t const*>(geometry.data()), geometry.size()});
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

StaticMeshAsset read_mesh(Json const& payload, std::filesystem::path const& project_root, bool recipe_only = false) {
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
        auto             bytes = load_bulk(project_root, payload.at("geometry"));
        std::ispanstream input(std::span(reinterpret_cast<char*>(bytes.data()), bytes.size()), std::ios::binary);
        auto geometry = read_static_mesh_bulk(input, bytes.size(), static_cast<unsigned>(version), source && !source->cutout_cells.empty());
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

Json write_image_based_environment(ImageBasedEnvironment const& environment, std::filesystem::path const& root) {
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

std::shared_ptr<ImageBasedEnvironment const> read_image_based_environment(Json const& value, std::filesystem::path const& root) {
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
        auto const bytes = load_bulk(root, entry.at("rgba_f32le"));
        auto const samples = std::size_t(width) * height * 4U;
        if (bytes.size() != samples * sizeof(float)) {
            throw std::runtime_error("Native environment float storage is truncated or oversized.");
        }
        core::LinearImage image{.width = width, .height = height, .pixels = std::vector<float>(samples)};
        for (std::size_t sample = 0; sample < samples; ++sample) {
            std::uint32_t bits = 0;
            for (unsigned byte = 0; byte < 4; ++byte) {
                bits |= static_cast<std::uint32_t>(bytes[sample * 4U + byte]) << (8U * byte);
            }
            image.pixels[sample] = std::bit_cast<float>(bits);
        }
        result->radiance_mips.push_back(std::move(image));
    }
    validate_image_based_environment(*result);
    return result;
}

Json write_medium_samples(std::span<float const> samples, std::filesystem::path const& root) {
    std::vector<std::uint8_t> bytes(samples.size_bytes());
    for (std::size_t sample = 0; sample < samples.size(); ++sample) {
        auto const bits = std::bit_cast<std::uint32_t>(samples[sample]);
        for (unsigned byte = 0; byte < 4; ++byte) {
            bytes[sample * 4U + byte] = static_cast<std::uint8_t>(bits >> (8U * byte));
        }
    }
    return publish_bulk(root, bytes);
}

void read_medium_samples(Json const& reference, std::filesystem::path const& root, std::span<float> samples) {
    if (samples.empty() || (!root.empty() && read_unsigned(reference.at("bytes")) != samples.size_bytes())) {
        throw std::invalid_argument("Native medium dimensions disagree with sample storage.");
    }
    auto const bytes = load_bulk(root, reference);
    if (bytes.size() != samples.size_bytes()) {
        throw std::invalid_argument("Invalid native medium sample count.");
    }
    for (std::size_t sample = 0; sample < samples.size(); ++sample) {
        std::uint32_t bits = 0;
        for (unsigned byte = 0; byte < 4; ++byte) {
            bits |= static_cast<std::uint32_t>(bytes[sample * 4U + byte]) << (8U * byte);
        }
        samples[sample] = std::bit_cast<float>(bits);
    }
}

std::shared_ptr<AbsorptionSpectrum const> read_absorption(Json const& data, std::filesystem::path const& root) {
    AbsorptionSpectrum::Samples samples;
    read_medium_samples(data, root, samples);
    return std::make_shared<AbsorptionSpectrum const>(samples);
}

Json write_density(DensityField const& field, std::filesystem::path const& root) {
    validate_density_field(field);
    auto matrix = Json::array();
    for (auto const& row : field.local_to_unit.m) {
        matrix.push_back({row[0], row[1], row[2]});
    }
    return {{"dimensions", field.grid->dimensions()},
            {"local_to_unit", std::move(matrix)},
            {"density_f32le", write_medium_samples(field.grid->density(), root)}};
}

std::shared_ptr<DensityField const> read_density(Json const& data, std::filesystem::path const& root) {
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

AssetPayload read_payload(Json const& payload, NativeAssetMetadata const& metadata, std::filesystem::path const& root) {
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
            return Texture2DAsset{.image = std::make_shared<ImageAsset const>(ImageAsset{std::move(encoded)}),
                                  .color_space = read_enum<TextureColorSpace>(payload.at("color_space"), color_spaces),
                                  .compression = *metadata.texture_compression,
                                  .generate_mips = payload.at("generate_mips").get<bool>(),
                                  .extent = extent};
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

Json write_environment(EnvironmentTextureAsset const& asset, std::filesystem::path const& project_root) {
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

Json write_payload(AssetPayload const& payload, std::filesystem::path const& project_root) {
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
                auto const extent = platform::texture_image_dimensions(asset.image->encoded);
                return {{"color_space", color_spaces.at(static_cast<std::size_t>(asset.color_space))},
                        {"compression", compressions.at(static_cast<std::size_t>(asset.compression))},
                        {"extent", Json::array({extent.width, extent.height})},
                        {"generate_mips", asset.generate_mips},
                        {"image", publish_bulk(project_root, asset.image->encoded)}};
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

AssetRecord make_record(NativeAssetMetadata metadata, AssetPayload payload, std::filesystem::path const& project_root) {
    return {
        .id = metadata.id,
        .name = std::move(metadata.name),
        .folder = {},
        .source = metadata.source.empty() ? metadata.source : (project_root / metadata.source).lexically_normal(),
        .source_key = std::move(metadata.source_key),
        .revision = metadata.revision,
        .payload = std::make_shared<AssetPayload const>(std::move(payload)),
        .import_provenance = std::move(metadata.import_provenance),
    };
}
} // namespace

std::string hash_asset_bytes(std::span<std::uint8_t const> bytes) { return digest(bytes); }

document_json::Json encode_local_terrain(StaticMeshAsset const& terrain, std::filesystem::path const& project_root) {
    return write_mesh(terrain, project_root, true);
}

std::shared_ptr<StaticMeshAsset const> decode_local_terrain(document_json::Json const& payload, std::filesystem::path const& project_root) {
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

NativeAssetMetadata inspect_native_asset(std::string_view json) {
    auto const document = Json::parse(json);
    auto       metadata = read_metadata(document);
    inspect_dependencies(metadata, read_object(document.at("payload")));
    return metadata;
}

AssetRecord decode_native_asset(std::string_view json, std::filesystem::path const& project_root) {
    auto const document = Json::parse(json);
    auto       metadata = read_metadata(document);
    auto       payload = read_payload(document.at("payload"), metadata, project_root);
    return make_record(std::move(metadata), std::move(payload), project_root);
}

std::string encode_native_asset(AssetRecord const& record, std::filesystem::path const& project_root) {
    if (!record.id || !record.has_payload() || record.revision == 0U) {
        throw std::invalid_argument("Invalid native asset record identity.");
    }
    Json document{
        {"schema_version", schema_version},
        {"id", asset_id_string(record.id)},
        {"kind", asset_kinds.at(static_cast<std::size_t>(record.kind()))},
        {"name", record.name},
        {"revision", record.revision},
    };
    if (!record.source.empty()) {
        auto const  relative = record.source.lexically_relative(project_root);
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
