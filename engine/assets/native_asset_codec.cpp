#include "engine/assets/native_asset_codec.h"

#include "engine/platform/atomic_file.h"
#include "engine/platform/image.h"
#include "engine/scene/components.h"
#include "engine/scene/material_edit.h"
#include "engine/scene/native_level.h"

#include <nlohmann/json.hpp>
#include <windows.h>
#include <bcrypt.h>

#include <algorithm>
#include <array>
#include <fstream>
#include <limits>
#include <spanstream>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <unordered_set>

namespace tajs::assets
    {
    namespace
        {
        using Json         = nlohmann::json;
        using MaterialMask = std::bitset <scene::material_property_count>;
        using scene::MaterialProperty;
        using scene::MaterialPropertyKind;

        constexpr std::uint64_t                    schema_version          = 2U;
        constexpr std::uint64_t                    mesh_bulk_version       = 1U;
        constexpr std::size_t                      first_texture           = static_cast <std::size_t>(MaterialProperty::BaseColorTexture);
        constexpr auto                             all_material_properties = ~MaterialMask{};
        constexpr std::array <std::string_view, 6U> asset_kinds{
                "static_mesh",
                "material",
                "material_instance",
                "texture_2d",
                "environment_texture",
                "composition"
                };
        constexpr std::array <std::string_view, 2U> composition_roles{"blueprint", "scene"};
        constexpr std::array <std::string_view, 3U> color_spaces{"automatic", "srgb", "linear"};
        constexpr std::array <std::string_view, 5U> compressions{"none", "bc1", "bc3", "bc5", "bc7"};
        constexpr std::array <std::string_view, 3U> addresses{"repeat", "clamp", "mirror"};
        constexpr std::array <std::string_view, 3U> collisions{"none", "bounds", "mesh_triangles"};
        constexpr std::array <std::string_view, 2U> import_source_modes{"standalone", "managed"};
        constexpr std::string_view                 hex_digits = "0123456789abcdef";

        template <class Enum, std::size_t Count> Enum read_enum(Json const & value, std::array <std::string_view, Count> const & options)
            {
            auto const name  = value . get <std::string>();
            auto const found = std::ranges::find(options, name);
            if (found == options . end())
                {
                throw std::runtime_error("Unknown native asset option '" + name + "'.");
                }
            return static_cast <Enum>(found - options . begin());
            }

        std::uint64_t read_unsigned(Json const & value, std::uint64_t const maximum = (std::numeric_limits <std::uint64_t>::max)())
            {
            if (!value . is_number_unsigned() || value . get <std::uint64_t>() > maximum)
                {
                throw std::runtime_error("Invalid unsigned number in a native asset.");
                }
            return value . get <std::uint64_t>();
            }

        Json const & read_array(Json const & value)
            {
            if (!value . is_array())
                {
                throw std::runtime_error("Expected an array in a native asset.");
                }
            return value;
            }

        Json const & read_object(Json const & value)
            {
            if (!value . is_object())
                {
                throw std::runtime_error("Expected an object in a native asset.");
                }
            return value;
            }

        float read_number(Json const & value)
            {
            if (!value . is_number())
                {
                throw std::runtime_error("Expected a number in a native asset material.");
                }
            return value . get <float>();
            }

        AssetId read_id(Json const & value)
            {
            auto const id = parse_asset_id(value . get <std::string>());
            if (!id)
                {
                throw std::runtime_error("A native asset identity cannot be zero.");
                }
            return id;
            }

        AssetId read_optional_id(Json const & value) { return value . is_null() ? AssetId{} : read_id(value); }
        Json    write_optional_id(AssetId const id) { return id ? Json(asset_id_string(id)) : Json(nullptr); }

        std::filesystem::path read_path(Json const & value)
            {
            auto const utf8 = value . get <std::string>();
            if (utf8 . find('\0') != std::string::npos)
                {
                throw std::runtime_error("An asset path contains a null character.");
                }
            return {std::u8string(utf8 . begin(), utf8 . end())};
            }

        std::string path_string(std::filesystem::path const & path)
            {
            auto const utf8 = path . generic_u8string();
            return {reinterpret_cast <char const *>(utf8 . data()), utf8 . size()};
            }

        NativeAssetMetadata read_metadata(Json const & document)
            {
            if (read_unsigned(document . at("schema_version"), schema_version) == 0U)
                {
                throw std::runtime_error("Unsupported native asset schema version.");
                }
            NativeAssetMetadata metadata{};
            metadata . id       = read_id(document . at("id"));
            metadata . kind     = read_enum <AssetKind>(document . at("kind"), asset_kinds);
            metadata . name     = document . at("name") . get <std::string>();
            metadata . revision = read_unsigned(document . at("revision"));
            if (metadata . revision == 0U || metadata . name . find_first_not_of(" \t") == std::string::npos ||
                metadata . name . find_first_of("\r\n/\\") != std::string::npos || metadata . name . find('\0') != std::string::npos)
                {
                throw std::runtime_error("Invalid native asset name or revision.");
                }
            if (auto const source = document . find("source"); source != document . end())
                {
                metadata . source     = read_path(source -> at("path"));
                metadata . source_key = source -> at("object") . get <std::string>();
                if (metadata . source . empty())
                    {
                    throw std::runtime_error("An import provenance needs a source path.");
                    }
                if (source -> contains("group"))
                    {
                    auto const & options    = source -> at("options");
                    auto         provenance = ImportProvenance{
                            .group               = read_id(source -> at("group")),
                            .importer            = source -> at("importer") . get <std::string>(),
                            .importer_version    = static_cast <std::uint32_t>(read_unsigned(source -> at("importer_version"), UINT32_MAX)),
                            .fingerprint         = source -> at("fingerprint") . get <std::string>(),
                            .imported_graph      = source -> value("imported_graph", std::string{}),
                            .original_source     = read_path(source -> at("original_path")),
                            .mode                = read_enum <ImportSourceMode>(options . at("source_mode"), import_source_modes),
                            .allow_index_matches = options . at("allow_index_matches") . get <bool>()
                            };
                    auto const is_hash = [](std::string_view const value)
                        {
                        return value . size() == 64U && value . find_first_not_of(hex_digits) == std::string_view::npos;
                        };
                    if (provenance . importer_version == 0U || provenance . importer . empty() || provenance . original_source . empty() ||
                        (!provenance . fingerprint . empty() && !is_hash(provenance . fingerprint)) ||
                        (!provenance . imported_graph . empty() && !is_hash(provenance . imported_graph)))
                        {
                        throw std::runtime_error("Invalid native asset import provenance.");
                        }
                    metadata . import_provenance = std::move(provenance);
                    }
                }
            if (metadata . kind == AssetKind::Composition)
                {
                metadata . composition_role = read_enum <CompositionRole>(document . at("role"), composition_roles);
                }
            if (auto const payload = document . find("payload"); metadata . kind == AssetKind::Texture2D && payload != document . end())
                {
                if (auto const extent = payload -> find("extent"); extent != payload -> end())
                    {
                    if (!extent -> is_array() || extent -> size() != 2U)
                        {
                        throw std::runtime_error("A texture extent needs width and height.");
                        }
                    auto const width  = read_unsigned(extent -> at(0U), 16'384U);
                    auto const height = read_unsigned(extent -> at(1U), 16'384U);
                    if (width == 0U || height == 0U)
                        {
                        throw std::runtime_error("A texture extent must be positive.");
                        }
                    metadata . texture_extent = {.width = static_cast <unsigned>(width), .height = static_cast <unsigned>(height)};
                    }
                }
            return metadata;
            }

        std::string digest(std::span <std::uint8_t const> bytes)
            {
            struct Algorithm
                {
                BCRYPT_ALG_HANDLE handle{};
                Algorithm()
                    {
                    if (BCryptOpenAlgorithmProvider(&handle, BCRYPT_SHA256_ALGORITHM, nullptr, 0U) < 0)
                        {
                        handle = nullptr;
                        }
                    }

                ~Algorithm()
                    {
                    if (handle != nullptr)
                        {
                        static_cast <void>(BCryptCloseAlgorithmProvider(handle, 0U));
                        }
                    }
                };
            static Algorithm const        sha256;
            std::array <std::uint8_t, 32U> hash{};
            if (bytes . size() > (std::numeric_limits <ULONG>::max)())
                {
                throw std::length_error("Native asset bulk exceeds the supported size.");
                }
            if (sha256 . handle == nullptr || BCryptHash(
                                               sha256 . handle,
                                               nullptr,
                                               0U,
                                               const_cast <PUCHAR>(bytes . data()),
                                               static_cast <ULONG>(bytes . size()),
                                               hash . data(),
                                               static_cast <ULONG>(hash . size())
                                              ) < 0)
                {
                throw std::runtime_error("Could not hash native asset bulk.");
                }
            std::string result;
            result . reserve(hash . size() * 2U);
            for (unsigned const byte : hash)
                {
                result . push_back(hex_digits[byte >> 4U]);
                result . push_back(hex_digits[byte & 15U]);
                }
            return result;
            }

        std::optional <DWORD> attributes(std::filesystem::path const & path)
            {
            if (auto const result = GetFileAttributesW(path . c_str()); result != INVALID_FILE_ATTRIBUTES)
                {
                if ((result & FILE_ATTRIBUTE_REPARSE_POINT) != 0U)
                    {
                    throw std::runtime_error("Native asset bulk cannot use a filesystem link or junction.");
                    }
                return result;
                }
            auto const error = GetLastError();
            if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND)
                {
                return std::nullopt;
                }
            throw std::filesystem::filesystem_error(
                                                    "Could not check native asset bulk",
                                                    path,
                                                    std::error_code(static_cast <int>(error), std::system_category())
                                                   );
            }

        std::filesystem::path bulk_path(std::filesystem::path const & project_root, std::string_view const hash, bool create_directory)
            {
            if (project_root . empty() || hash . size() != 64U || hash . find_first_not_of(hex_digits) != std::string_view::npos)
                {
                throw std::runtime_error("Invalid native asset bulk location or digest.");
                }
            auto const directory = project_root / native_bulk_directory_name;
            auto       type      = attributes(directory);
            if (!type . has_value() && create_directory)
                {
                static_cast <void>(std::filesystem::create_directory(directory));
                type = attributes(directory);
                }
            if (!type . has_value() || (*type & FILE_ATTRIBUTE_DIRECTORY) == 0U)
                {
                throw std::runtime_error("The project native asset bulk directory is missing or invalid.");
                }
            return directory / (std::string(hash) + ".bin");
            }

        std::vector <std::uint8_t> load_bulk(std::filesystem::path const & project_root, Json const & reference)
            {
            auto const hash = reference . at("sha256") . get <std::string>();
            auto const size = read_unsigned(reference . at("bytes"), (std::numeric_limits <ULONG>::max)());
            auto const path = bulk_path(project_root, hash, false);
            auto const type = attributes(path);
            if (!type . has_value() || (*type & FILE_ATTRIBUTE_DIRECTORY) != 0U || size == 0U)
                {
                throw std::runtime_error("Missing or invalid native asset bulk '" + hash + "'.");
                }
            std::ifstream input(path, std::ios::binary | std::ios::ate);
            if (!input || input . tellg() != static_cast <std::streamoff>(size) || !input . seekg(0))
                {
                throw std::runtime_error("Native asset bulk has the wrong size '" + hash + "'.");
                }
            std::vector <std::uint8_t> bytes(static_cast <std::size_t>(size));
            if (!input . read(reinterpret_cast <char *>(bytes . data()), static_cast <std::streamsize>(size)) ||
                input . peek() != std::char_traits <char>::eof() || input . bad() || digest(bytes) != hash)
                {
                throw std::runtime_error("Native asset bulk is damaged '" + hash + "'.");
                }
            return bytes;
            }

        bool matching_bulk(std::filesystem::path const & path, std::span <std::uint8_t const> bytes)
            {
            std::ifstream source(path, std::ios::binary | std::ios::ate);
            if (!source || source . tellg() != static_cast <std::streamoff>(bytes . size()) || !source . seekg(0))
                {
                return false;
                }
            std::array <std::uint8_t, 64U * 1024U> buffer{};
            while (!bytes . empty())
                {
                auto const count = (std::min)(bytes . size(), buffer . size());
                if (!source . read(reinterpret_cast <char *>(buffer . data()), static_cast <std::streamsize>(count)) ||
                    !std::ranges::equal(std::span(buffer) . first(count), bytes . first(count)))
                    {
                    return false;
                    }
                bytes = bytes . subspan(count);
                }
            return source . peek() == std::char_traits <char>::eof() && !source . bad();
            }

        Json publish_bulk(std::filesystem::path const & project_root, std::span <std::uint8_t const> bytes)
            {
            if (bytes . empty())
                {
                throw std::runtime_error("A native asset bulk payload cannot be empty.");
                }
            auto const hash = digest(bytes);
            auto const path = bulk_path(project_root, hash, true);
            if (auto const type = attributes(path))
                {
                if ((*type & FILE_ATTRIBUTE_DIRECTORY) != 0U || !matching_bulk(path, bytes))
                    {
                    throw std::runtime_error("Existing native asset bulk is damaged '" + hash + "'.");
                    }
                }
            else
                {
                platform::write_atomic_file(
                                            path,
                                            [&](std::ostream & output)
                                                {
                                                static_cast <void>(output . write(
                                                               reinterpret_cast <char const *>(bytes . data()),
                                                               static_cast <std::streamsize>(bytes . size())
                                                              ));
                                                }
                                           );
                }
            return {{"sha256", hash}, {"bytes", bytes . size()}};
            }

        Json write_binding(AssetTextureBinding const & binding)
            {
            if (!binding . texture)
                {
                return nullptr;
                }
            return {
                    {"texture", asset_id_string(binding . texture)},
                    {"texcoord", binding . texcoord},
                    {"address_u", addresses . at(static_cast <std::size_t>(binding . address_u))},
                    {"address_v", addresses . at(static_cast <std::size_t>(binding . address_v))}
                    };
            }

        AssetTextureBinding read_binding(Json const & serialized)
            {
            if (serialized . is_null())
                {
                return {};
                }
            return {
                    .texture = read_id(serialized . at("texture")),
                    .texcoord = static_cast <unsigned>(read_unsigned(serialized . at("texcoord"), 1U)),
                    .address_u = read_enum <TextureAddress>(serialized . at("address_u"), addresses),
                    .address_v = read_enum <TextureAddress>(serialized . at("address_v"), addresses)
                    };
            }

        Json write_material(MaterialAsset const & asset, MaterialMask const & active, bool const include_cleared_bindings)
            {
            auto result = Json::object();
            for (std::size_t index = 0U; index < scene::material_properties . size(); ++index)
                {
                if (!active . test(index))
                    {
                    continue;
                    }
                auto const property = static_cast <MaterialProperty>(index);
                auto const key      = scene::material_properties[index] . name;
                if (index >= first_texture)
                    {
                    if (auto const & binding = asset . textures[index - first_texture]; binding . texture || include_cleared_bindings)
                        {
                        result[key] = write_binding(binding);
                        }
                    continue;
                    }
                result[key] = std::visit(
                                         []<class T>(T const & value) -> Json
                                             {
                                             if constexpr (std::is_same_v <T, DirectX::XMFLOAT3>)
                                                 {
                                                 return Json::array({value . x, value . y, value . z});
                                                 }
                                             else
                                                 {
                                                 return value;
                                                 }
                                             },
                                         scene::material_property_value(asset . surface, property)
                                        );
                }
            return result;
            }

        MaterialAsset read_material(Json const & serialized, MaterialMask & present)
            {
            MaterialAsset result{};
            for (auto const & [key, value] : read_object(serialized) . items())
                {
                auto const found = std::ranges::find(scene::material_properties, key, &scene::MaterialPropertyMetadata::name);
                if (found == scene::material_properties . end())
                    {
                    throw std::runtime_error("Unknown native material property '" + key + "'.");
                    }
                auto const index    = static_cast <std::size_t>(found - scene::material_properties . begin());
                auto const property = static_cast <MaterialProperty>(index);
                static_cast <void>(present . set(index));
                switch (found -> kind)
                    {
                    case MaterialPropertyKind::Number:
                        static_cast <void>(scene::material_detail::set_value(result . surface, property, read_number(value)));
                        break;
                    case MaterialPropertyKind::Color:
                        if (read_array(value) . size() != 3U)
                            {
                            throw std::runtime_error("A native material color needs three values.");
                            }
                        scene::material_detail::set_value(
                                                          result . surface,
                                                          property,
                                                          DirectX::XMFLOAT3{
                                                          read_number(value[0U]),
                                                          read_number(value[1U]),
                                                          read_number(value[2U])
                                                          }
                                                         );
                        break;
                    case MaterialPropertyKind::Toggle:
                        static_cast <void>(scene::material_detail::set_value(result . surface, property, value . get <bool>()));
                        break;
                    case MaterialPropertyKind::Texture:
                        result . textures[index - first_texture] = read_binding(value);
                        break;
                    }
                }
            return result;
            }

        std::vector <MaterialSlot> read_material_slots(Json const & payload)
            {
            std::vector <MaterialSlot>       result;
            std::unordered_set <std::string> slot_names;
            std::unordered_set <std::string> slot_ids;
            for (auto const & slot : read_array(payload . at("material_slots")))
                {
                auto const name = slot . at("name") . get <std::string>();
                if (name . find_first_not_of(" \t") == std::string::npos || name . find_first_of("\r\n") != std::string::npos ||
                    name . find('\0') != std::string::npos || !slot_names . insert(name) . second)
                    {
                    throw std::runtime_error("A native mesh needs distinct, single-line slot names.");
                    }
                result . push_back(
                                   {
                                   .name = name,
                                   .material = read_optional_id(slot . at("material")),
                                   .id = slot . value("id", name),
                                   .source_key = slot . value("source_key", std::string{})
                                   }
                                  );
                if (auto const & id = result . back() . identifier();
                    !slot_ids . insert(id) . second || id . find_first_not_of(" \t\r\n") == std::string::npos || id . find('\0') != std::string::npos)
                    {
                    throw std::runtime_error("A native mesh needs distinct material slot IDs.");
                    }
                }
            return result;
            }

        void inspect_dependencies(NativeAssetMetadata & metadata, Json const & payload)
            {
            auto &     dependencies     = metadata . dependencies;
            auto const include_textures = [&](Json const & parameters)
                {
                MaterialMask present;
                auto const   material = read_material(parameters, present);
                for (auto const & binding : material . textures)
                    {
                    dependencies . push_back(binding . texture);
                    }
                };
            switch (metadata . kind)
                {
                case AssetKind::StaticMesh:
                    for (auto const & slot : read_material_slots(payload))
                        {
                        dependencies . push_back(slot . material);
                        metadata . mesh_slots . push_back(slot . identifier());
                        }
                    break;
                case AssetKind::Material:
                    include_textures(payload . at("parameters"));
                    break;
                case AssetKind::MaterialInstance:
                    dependencies . push_back(read_id(payload . at("parent")));
                    include_textures(payload . at("overrides"));
                    break;
                case AssetKind::Composition:
                    {
                    auto graph                 = scene::inspect_native_graph_references(payload . at("graph") . dump());
                    dependencies               = std::move(graph . dependencies);
                    metadata . slot_references = std::move(graph . mesh_slots);
                    return;
                    }
                case AssetKind::Texture2D:
                case AssetKind::EnvironmentTexture:
                    break;
                }
            static_cast <void>(std::erase(dependencies, AssetId{}));
            std::ranges::sort(dependencies);
            auto const duplicate = std::ranges::unique(dependencies);
            static_cast <void>(dependencies . erase(duplicate . begin(), duplicate . end()));
            }

        Json write_mesh(StaticMeshAsset const & asset, std::filesystem::path const & project_root)
            {
            auto slots = Json::array();
            for (auto const & slot : asset . slots)
                {
                Json authored{{"id", slot . identifier()}, {"name", slot . name}, {"material", write_optional_id(slot . material)}};
                if (!slot . source_key . empty())
                    {
                    authored["source_key"] = slot . source_key;
                    }
                slots . push_back(std::move(authored));
                }
            auto sections = Json::array();
            for (auto const & primitive : asset . primitives)
                {
                Json section{{"slot", asset . slots . at(primitive . slot) . identifier()}};
                if (primitive . authored_outward_normals)
                    {
                    section["outward_normals"] = true;
                    }
                if (primitive . cylindrical_bounds)
                    {
                    section["unit_cylinder_bounds"] = true;
                    }
                sections . push_back(std::move(section));
                }
            std::ostringstream output(std::ios::binary);
            write_static_mesh_bulk(output, asset);
            auto const geometry = output . view();
            auto       payload  = Json{
                    {"material_slots", std::move(slots)},
                    {"sections", std::move(sections)},
                    {"collision", collisions . at(static_cast <unsigned>(asset . collision))},
                    {"geometry_version", mesh_bulk_version},
                    {
                    "geometry",
                    publish_bulk(project_root, {reinterpret_cast <std::uint8_t const *>(geometry . data()), geometry . size()})
                    }
                    };
            if (asset . weld_vertices)
                {
                payload["geometry_settings"] = {{"weld_vertices", true}};
                }
            if (asset . collision_padding_m != 0.0F)
                {
                payload["collision_settings"] = {{"bounds_padding_m", asset . collision_padding_m}};
                }
            return payload;
            }

        StaticMeshAsset read_mesh(Json const & payload, std::filesystem::path const & project_root)
            {
            if (read_unsigned(payload . at("geometry_version")) != mesh_bulk_version)
                {
                throw std::runtime_error("Unsupported native mesh geometry version.");
                }
            StaticMeshAsset asset;
            if (auto const entry = payload . find("collision"); entry != payload . end())
                {
                asset . collision = read_enum <SharedCollision>(*entry, collisions);
                }
            if (auto const settings = payload . find("geometry_settings"); settings != payload . end())
                {
                asset . weld_vertices = settings -> value("weld_vertices", false);
                }
            if (auto const settings = payload . find("collision_settings"); settings != payload . end())
                {
                asset . collision_padding_m = settings -> value("bounds_padding_m", 0.F);
                }
            asset . slots             = read_material_slots(payload);
            auto const   sections     = payload . find("sections");
            auto const & section_data = read_array(sections == payload . end() ? payload . at("primitive_slots") : *sections);
            if (asset . slots . empty() || section_data . empty())
                {
                throw std::runtime_error("A native mesh needs geometry and material slots.");
                }
            auto             bytes = load_bulk(project_root, payload . at("geometry"));
            std::ispanstream input(std::span(reinterpret_cast <char *>(bytes . data()), bytes . size()), std::ios::binary);
            auto             geometry = read_static_mesh_bulk(input, bytes . size());
            if (geometry . size() != section_data . size())
                {
                throw std::runtime_error("Native mesh geometry and section counts disagree.");
                }
            for (std::size_t index = 0U; index < geometry . size(); ++index)
                {
                auto const & section = section_data[index];
                if (sections == payload . end())
                    {
                    auto const slot = static_cast <unsigned>(read_unsigned(section, asset . slots . size() - 1U));
                    asset . primitives . push_back({.mesh = std::move(geometry[index]), .slot = slot});
                    }
                else
                    {
                    auto const id   = section . at("slot") . get <std::string>();
                    auto const slot = std::ranges::find(asset . slots, id, &MaterialSlot::identifier);
                    if (slot == asset . slots . end())
                        {
                        throw std::runtime_error("The mesh section references an unknown slot.");
                        }
                    asset . primitives . push_back(
                                                   {
                                                   .mesh = std::move(geometry[index]),
                                                   .slot = static_cast <unsigned>(slot - asset . slots . begin()),
                                                   .authored_outward_normals = section . value("outward_normals", false),
                                                   .cylindrical_bounds = section . value("unit_cylinder_bounds", false)
                                                   }
                                                  );
                    }
                }
            return asset;
            }

        Json write_composition(CompositionAsset const & asset)
            {
            auto const composition = scene::decode_native_graph(asset . graph);
            auto       references  = asset . references;
            std::ranges::sort(references);
            if (scene::scene_asset_references(composition) != references)
                {
                throw std::runtime_error("Composition dependency metadata does not match its graph.");
                }
            return Json::parse(scene::encode_native_graph(composition));
            }

        AssetPayload read_payload(Json const & payload, NativeAssetMetadata const & metadata, std::filesystem::path const & root)
            {
            switch (metadata . kind)
                {
                case AssetKind::StaticMesh:
                    return read_mesh(payload, root);
                case AssetKind::Material:
                    {
                    MaterialMask present;
                    if (payload . value("shading_model", std::string("pbr")) != "pbr")
                        {
                        throw std::runtime_error("Unknown shading model.");
                        }
                    return read_material(payload . at("parameters"), present);
                    }
                case AssetKind::MaterialInstance:
                    {
                    MaterialMask present;
                    auto         overrides = read_material(payload . at("overrides"), present);
                    return MaterialInstanceAsset{.parent = read_id(payload . at("parent")), .overrides = std::move(overrides), .overridden = present};
                    }
                case AssetKind::Texture2D:
                    {
                    auto       encoded = load_bulk(root, payload . at("image"));
                    auto const extent  = metadata . texture_extent;
                    if (extent . width != 0U)
                        {
                        auto const actual = platform::texture_image_dimensions(encoded);
                        if (extent != TextureExtent{.width = actual . width, .height = actual . height})
                            {
                            throw std::runtime_error("Texture extent does not match native image data.");
                            }
                        }
                    return Texture2DAsset{
                            .image = std::make_shared <ImageAsset const>(ImageAsset{std::move(encoded)}),
                            .color_space = read_enum <TextureColorSpace>(payload . at("color_space"), color_spaces),
                            .compression = read_enum <TextureCompression>(payload . at("compression"), compressions),
                            .generate_mips = payload . at("generate_mips") . get <bool>(),
                            .extent = extent
                            };
                    }
                case AssetKind::EnvironmentTexture:
                    return EnvironmentTextureAsset{load_bulk(root, payload . at("image"))};
                case AssetKind::Composition:
                    {
                    auto graph      = payload . at("graph") . dump();
                    auto references = scene::scene_asset_references(scene::decode_native_graph(graph));
                    return CompositionAsset{.graph = std::move(graph), .references = std::move(references), .role = metadata . composition_role . value()};
                    }
                }
            throw std::runtime_error("Unknown native asset kind.");
            }

        Json write_payload(AssetPayload const & payload, std::filesystem::path const & project_root)
            {
            return std::visit(
                              [&]<class T>(T const & asset) -> Json
                                  {
                                  if constexpr (std::is_same_v <T, StaticMeshAsset>)
                                      {
                                      return write_mesh(asset, project_root);
                                      }
                                  else if constexpr (std::is_same_v <T, MaterialAsset>)
                                      {
                                      if (asset . shading_model != ShadingModel::PhysicallyBased)
                                          {
                                          throw std::runtime_error("Unknown shading model.");
                                          }
                                      return {
                                              {"shading_model", "pbr"},
                                              {"parameters", write_material(asset, all_material_properties, false)}
                                              };
                                      }
                                  else if constexpr (std::is_same_v <T, MaterialInstanceAsset>)
                                      {
                                      return {
                                              {"parent", asset_id_string(asset . parent)},
                                              {"overrides", write_material(asset . overrides, asset . overridden, true)}
                                              };
                                      }
                                  else if constexpr (std::is_same_v <T, Texture2DAsset>)
                                      {
                                      if (!asset . image)
                                          {
                                          throw std::runtime_error("A native texture needs an image.");
                                          }
                                      auto const extent = platform::texture_image_dimensions(asset . image -> encoded);
                                      return {
                                              {"color_space", color_spaces . at(static_cast <std::size_t>(asset . color_space))},
                                              {"compression", compressions . at(static_cast <std::size_t>(asset . compression))},
                                              {"extent", Json::array({extent . width, extent . height})},
                                              {"generate_mips", asset . generate_mips},
                                              {"image", publish_bulk(project_root, asset . image -> encoded)}
                                              };
                                      }
                                  else if constexpr (std::is_same_v <T, EnvironmentTextureAsset>)
                                      {
                                      return {{"image", publish_bulk(project_root, asset . encoded)}};
                                      }
                                  else if constexpr (std::is_same_v <T, CompositionAsset>)
                                      {
                                      return {{"graph", write_composition(asset)}};
                                      }
                                  else
                                      {
                                      throw std::runtime_error("A level is an independent .tlevel document.");
                                      }
                                  },
                              payload
                             );
            }
        } // namespace

    std::string hash_asset_bytes(std::span <std::uint8_t const> bytes) { return digest(bytes); }

    NativeAssetMetadata inspect_native_asset(std::string_view json)
        {
        auto const document = Json::parse(json);
        auto       metadata = read_metadata(document);
        inspect_dependencies(metadata, read_object(document . at("payload")));
        return metadata;
        }

    AssetRecord decode_native_asset(std::string_view json, std::filesystem::path const & project_root)
        {
        auto const document = Json::parse(json);
        auto       metadata = read_metadata(document);
        return AssetRecord{
                .id = metadata . id,
                .name = std::move(metadata . name),
                .folder = {},
                .source = metadata . source . empty() ? metadata . source : (project_root / metadata . source) . lexically_normal(),
                .source_key = std::move(metadata . source_key),
                .revision = metadata . revision,
                .payload = std::make_shared <AssetPayload const>(read_payload(document . at("payload"), metadata, project_root)),
                .import_provenance = std::move(metadata . import_provenance),
                };
        }

    std::string encode_native_asset(AssetRecord const & record, std::filesystem::path const & project_root)
        {
        if (!record . id || !record . has_payload() || record . revision == 0U)
            {
            throw std::invalid_argument("Invalid native asset record identity.");
            }
        Json document{
                {"schema_version", schema_version},
                {"id", asset_id_string(record . id)},
                {"kind", asset_kinds . at(static_cast <std::size_t>(record . kind()))},
                {"name", record . name},
                {"revision", record . revision},
                };
        if (!record . source . empty())
            {
            auto const   relative    = record . source . lexically_relative(project_root);
            auto const & source_path = relative . empty() || *relative . begin() == L".." ? record . source : relative;
            document["source"]       = {{"path", path_string(source_path)}, {"object", record . source_key}};
            if (auto const & provenance = record . import_provenance)
                {
                auto & source              = document["source"];
                source["group"]            = asset_id_string(provenance -> group);
                source["importer"]         = provenance -> importer;
                source["importer_version"] = provenance -> importer_version;
                source["fingerprint"]      = provenance -> fingerprint;
                source["original_path"]    = path_string(provenance -> original_source);
                source["options"]          = {
                        {"source_mode", import_source_modes . at(static_cast <std::size_t>(provenance -> mode))},
                        {"allow_index_matches", provenance -> allow_index_matches}
                        };
                if (!provenance -> imported_graph . empty())
                    {
                    source["imported_graph"] = provenance -> imported_graph;
                    }
                }
            }
        if (auto const * composition = record . get <CompositionAsset>())
            {
            document["role"] = composition_roles . at(static_cast <std::size_t>(composition -> role));
            }
        static_cast <void>(read_metadata(document));
        document["payload"] = write_payload(*record . payload_data(), project_root);
        return document . dump(2) + '\n';
        }
    } // namespace tajs::assets
