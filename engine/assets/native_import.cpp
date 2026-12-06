#include "engine/assets/native_import.h"
#include "engine/assets/native_asset_codec.h"

#include "engine/platform/atomic_file.h"
#include "engine/platform/hdr_image.h"
#include "engine/platform/image.h"
#include "engine/scene/material_edit.h"
#include "engine/scene/components.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <windows.h>

namespace tajs::assets
    {
    namespace
        {
        namespace fs = std::filesystem;
        constexpr auto gltf_importer  = "gltf";
        constexpr auto image_importer = "image";

        std::string path_text(fs::path const & path)
            {
            auto const text = path . generic_u8string();
            return {reinterpret_cast <char const *>(text . data()), text . size()};
            }

        std::string hash_text(std::string_view const text)
            {
            return hash_asset_bytes({reinterpret_cast <std::uint8_t const *>(text . data()), text . size()});
            }

        std::string graph_fingerprint(std::string_view const graph)
            {
            return hash_text(scene::encode_native_graph(scene::decode_native_graph(graph)));
            }

        bool same_path(fs::path const & left, fs::path const & right)
            {
            return _wcsicmp(left . c_str(), right . c_str()) == 0;
            }

        struct ImportRun
            {
            fs::path                         source;
            std::optional <ImportProvenance> provenance{};
            bool                             refresh = false;
            std::unordered_set <std::string> ambiguous{};

            bool preserve_existing(std::optional <ImportProvenance> const & previous, std::string_view key)
                {
                if (!provenance . has_value() || provenance -> allow_index_matches || key . find(":index:") == std::string_view::npos ||
                    (previous && previous -> fingerprint == provenance -> fingerprint))
                    {
                    return false;
                    }
                static_cast <void>(ambiguous . emplace(key));
                return true;
                }
            };

        std::string utf8_stem(std::filesystem::path const & path)
            {
            auto const text = path . stem() . u8string();
            return {reinterpret_cast <char const *>(text . data()), text . size()};
            }

        std::string clean_import_name(std::string name)
            {
            for (auto & character : name)
                {
                if (static_cast <unsigned char>(character) < 32U || std::string_view(R"(<>:"/\|?*)") . contains(character))
                    {
                    character = '_';
                    }
                }
            return name . empty() ? "Imported" : name;
            }

        AssetId store(
                AssetDatabase &               database,
                ImportRun const &             run,
                std::string                   key,
                std::string                   name,
                std::filesystem::path const & folder,
                AssetPayload                  payload,
                bool const                    refresh,
                std::string                   imported_graph = {}
                )
            {
            auto provenance = run . provenance;
            if (provenance)
                {
                provenance -> imported_graph = std::move(imported_graph);
                }
            if (auto const * record = database . find(run . source, key))
                {
                auto const id = record -> id;
                if (refresh)
                    {
                    database . replace(id, std::move(payload));
                    }
                if (provenance)
                    {
                    database . set_import_source(id, run . source, std::move(*provenance));
                    }
                return id;
                }
            name                  = clean_import_name(std::move(name));
            std::string candidate = name;
            for (unsigned suffix = 2U; std::ranges::any_of(
                                                          database . records(),
                                                          [&](auto const & entry)
                                                              {
                                                              return entry . folder == folder && entry . name == candidate;
                                                              }
                                                         ); ++suffix)
                {
                candidate = name + " " + std::to_string(suffix);
                }
            return database . create(std::move(candidate), std::move(payload), folder, run . source, std::move(key), std::move(provenance));
            }

        AssetId import_image(
                AssetDatabase & database,
                ImportRun &     run,
                std::string     key,
                std::string     name,
                Texture2DAsset  texture,
                bool const      refresh
                )
            {
            if (auto const * record = database . find(run . source, key))
                {
                if (!refresh || run . preserve_existing(record -> import_provenance, key))
                    {
                    return record -> id;
                    }
                if (auto const * previous = record -> get <Texture2DAsset>())
                    {
                    texture . color_space   = previous -> color_space;
                    texture . compression   = previous -> compression;
                    texture . generate_mips = previous -> generate_mips;
                    }
                }
            if (texture . extent . width == 0U)
                {
                auto const [width, height] = platform::texture_image_dimensions(texture . image -> encoded);
                texture . extent = {.width = width, .height = height};
                }
            return store(database, run, std::move(key), std::move(name), L"Textures", std::move(texture), refresh);
            }

        std::vector <std::uint8_t> read_texture_bytes(std::filesystem::path const & source)
            {
            constexpr std::uint64_t maximum = 256ULL * 1024U * 1024U;
            std::ifstream           file(source, std::ios::binary | std::ios::ate);
            auto const              length = file . tellg();
            if (length <= 0 || static_cast <std::uint64_t>(length) > maximum)
                {
                throw std::runtime_error("Texture source must be readable and within the 256 MiB import limit.");
                }
            std::vector <std::uint8_t> bytes(static_cast <std::size_t>(length));
            if (file . seekg(0) . fail() ||
                file . read(reinterpret_cast <char *>(bytes . data()), static_cast <std::streamsize>(bytes . size())) . fail() ||
                file . peek() != std::char_traits <char>::eof() || file . bad())
                {
                throw std::runtime_error("Could not read the entire texture source.");
                }
            return bytes;
            }
        } // namespace

    namespace
        {
        std::vector <AssetId> import_gltf_meshes(AssetDatabase & staged, GltfAsset const & gltf, ImportRun & run)
            {
            std::unordered_map <ImageAsset const *, AssetId> images;
            for (auto const & image : gltf . images)
                {
                auto const id = import_image(
                                             staged,
                                             run,
                                             "texture:" + image . key,
                                             image . name,
                                             Texture2DAsset{.image = image . image},
                                             run . refresh
                                            );
                static_cast <void>(images . emplace(image . image . get(), id));
                }
            auto const default_material = [&](std::size_t const index)
                {
                auto const & identity = gltf . material_sources . at(index);
                auto const   key      = "material:" + identity . key;
                if (auto const * record = staged . find(run . source, key))
                    {
                    if (!run . refresh || run . preserve_existing(record -> import_provenance, key))
                        {
                        return record -> id;
                        }
                    auto const id = record -> id;
                    if (run . provenance)
                        {
                        staged . set_import_source(id, run . source, *run . provenance);
                        }
                    return id;
                    }
                if (identity . surface == nullptr)
                    {
                    throw std::invalid_argument("The imported primitive is missing its material data.");
                    }
                MaterialAsset material{.surface = *identity . surface, .textures = {}};
                for (std::size_t slot = 0U; slot < material . textures . size(); ++slot)
                    {
                    auto const property = static_cast <scene::MaterialProperty>(
                        static_cast <unsigned>(scene::MaterialProperty::BaseColorTexture) + slot);
                    if (auto const & binding = scene::material_texture(material . surface, property); binding . image)
                        {
                        material . textures[slot] = {
                                .texture = images . at(binding . image . get()),
                                .texcoord = binding . texcoord,
                                .address_u = binding . address_u,
                                .address_v = binding . address_v
                                };
                        scene::material_detail::set_texture_binding(material . surface, property, {});
                        }
                    }
                return store(staged, run, key, identity . name, L"Materials", std::move(material), false);
                };

            std::vector <AssetId> imported(gltf . mesh_sources . size());
            for (std::size_t i = 0U; i < imported . size(); ++i)
                {
                auto const & entry = gltf . mesh_sources[i];
                if (entry . primitives . empty())
                    {
                    continue;
                    }
                auto const   source_key = "mesh:" + entry . key;
                auto const * previous   = staged . find(run . source, source_key);
                if (previous != nullptr && (!run . refresh || run . preserve_existing(previous -> import_provenance, source_key)))
                    {
                    imported[i] = previous -> id;
                    continue;
                    }
                // Retain the old payload while dependent material insertion can grow the registry.
                auto const   old_payload     = previous != nullptr ? previous -> payload_data() : nullptr;
                auto const * old_mesh        = old_payload ? std::get_if <StaticMeshAsset>(old_payload . get()) : nullptr;
                auto const   previous_import = previous != nullptr ? previous -> import_provenance : std::nullopt;
                // Reimport replaces source geometry while retaining native slot edits and collision policy.
                auto         mesh            = old_mesh != nullptr ? *old_mesh : StaticMeshAsset{};
                mesh . primitives . clear();
                mesh . primitives . reserve(entry . primitives . size());
                std::unordered_map <std::string_view, unsigned> slots;
                for (auto const index : entry . primitives)
                    {
                    auto const & identity         = gltf . material_sources . at(index);
                    auto const   [slot, inserted] = slots . try_emplace(identity . key, static_cast <unsigned>(mesh . slots . size()));
                    if (inserted)
                        {
                        if (old_mesh != nullptr && std::ranges::contains(old_mesh -> slots, identity . key, &MaterialSlot::source_key))
                            {
                            static_cast <void>(run . preserve_existing(previous_import, "material:" + identity . key));
                            }
                        auto name = clean_import_name(identity . name);
                        auto old  = std::ranges::find(mesh . slots, identity . key, &MaterialSlot::source_key);
                        if (old == mesh . slots . end())
                            {
                            old = std::ranges::find_if(
                                                       mesh . slots,
                                                       [&](auto const & candidate)
                                                           {
                                                           return candidate . source_key . empty() && candidate . name == name;
                                                           }
                                                      );
                            }
                        if (old != mesh . slots . end())
                            {
                            slot -> second = static_cast <unsigned>(old - mesh . slots . begin());
                            if (old -> id . empty())
                                {
                                old -> id = old -> name;
                                }
                            old -> source_key = identity . key;
                            }
                        else
                            {
                            auto const base_name = name;
                            for (unsigned suffix = 2U; std::ranges::find(mesh . slots, name, &MaterialSlot::name) != mesh . slots . end(); ++
                                 suffix)
                                {
                                name = base_name + " " + std::to_string(suffix);
                                }
                            mesh . slots . push_back(
                                                     {
                                                     .name = std::move(name),
                                                     .material = default_material(index),
                                                     .id = asset_id_string(new_asset_id()),
                                                     .source_key = identity . key
                                                     }
                                                    );
                            }
                        }
                    auto const & geometry = gltf . meshes . at(index);
                    mesh . primitives . push_back({.mesh = mesh . weld_vertices ? weld_mesh_vertices(*geometry) : geometry, .slot = slot -> second});
                    }
                imported[i] = store(staged, run, source_key, entry . name, L"Meshes", std::move(mesh), run . refresh);
                }
            return imported;
            }

        CompositionAsset build_gltf_composition(fs::path const & input, GltfAsset const & gltf, std::vector <AssetId> const & meshes)
            {
            scene::LevelDocument definition;
            scene::SceneObject   root;
            root . name        = clean_import_name(utf8_stem(input));
            root . id          = scene::allocate_entity_id(definition);
            auto const root_id = root . id;
            definition . objects . push_back(std::move(root));
            definition . objects . reserve(gltf . nodes . size() + 1U);
            std::vector <scene::EntityId> ids;
            ids . reserve(gltf . nodes . size());
            for (auto const & node : gltf . nodes)
                {
                auto const parent = node . parent ? ids . at(*node . parent) : root_id;
                if (node . mesh)
                    {
                    ids . push_back(scene::place_mesh(definition, meshes . at(*node . mesh), clean_import_name(node . name)));
                    }
                else
                    {
                    scene::SceneObject group;
                    group . id     = scene::allocate_entity_id(definition);
                    group . name   = clean_import_name(node . name);
                    group . parent = parent;
                    ids . push_back(group . id);
                    definition . objects . push_back(std::move(group));
                    }
                auto & entity              = definition . objects . back();
                entity . parent            = parent;
                entity . local_basis       = node . transform;
                entity . position          = {node . transform . _41, node . transform . _42, node . transform . _43};
                entity . local_basis . _41 = 0.0F;
                entity . local_basis . _42 = 0.0F;
                entity . local_basis . _43 = 0.0F;
                }
            return scene::capture_composition(definition, root_id);
            }
        } // namespace

    std::vector <AssetId> import_gltf_assets(
            AssetDatabase &   database,
            fs::path const &  input,
            GltfAsset const & gltf,
            bool const        reimport
            )
        {
        auto      staged = database;
        ImportRun run{.source = fs::weakly_canonical(fs::absolute(input)), .refresh = reimport};
        auto      imported = import_gltf_meshes(staged, gltf, run);
        staged . validate();
        database = std::move(staged);
        return imported;
        }

    AssetId import_gltf_composition(
            AssetDatabase &   database,
            fs::path const &  input,
            GltfAsset const & gltf,
            bool const        reimport
            )
        {
        auto       staged = database;
        ImportRun  run{.source = fs::weakly_canonical(fs::absolute(input)), .refresh = reimport};
        auto const meshes = import_gltf_meshes(staged, gltf, run);
        auto const result = store(
                                  staged,
                                  run,
                                  "prefab",
                                  utf8_stem(input),
                                  L"Blueprints",
                                  build_gltf_composition(input, gltf, meshes),
                                  reimport
                                 );
        staged . validate();
        database = std::move(staged);
        return result;
        }

    namespace
        {
        AssetPayload decode_texture_source(std::vector <std::uint8_t> bytes, AssetKind const kind)
            {
            if (kind == AssetKind::EnvironmentTexture)
                {
                static_cast <void>(platform::decode_radiance_hdr(bytes));
                return EnvironmentTextureAsset{std::move(bytes)};
                }
            if (kind != AssetKind::Texture2D)
                {
                throw std::invalid_argument("Expected a texture asset kind.");
                }
            static_cast <void>(platform::decode_texture_image(bytes, 1U));
            auto const [width, height] = platform::texture_image_dimensions(bytes);
            return Texture2DAsset{
                    .image  = std::make_shared <ImageAsset const>(ImageAsset{std::move(bytes)}),
                    .extent = {.width = width, .height = height}
                    };
            }

        AssetId import_image_source(AssetDatabase & database, AssetPayload payload, ImportRun & run)
            {
            auto name = utf8_stem(run . source);
            if (auto * texture = std::get_if <Texture2DAsset>(&payload))
                {
                return import_image(database, run, "texture", std::move(name), std::move(*texture), run . refresh);
                }
            if (!std::holds_alternative <EnvironmentTextureAsset>(payload))
                {
                throw std::invalid_argument("Expected a texture payload.");
                }
            return store(database, run, "environment", std::move(name), L"Environments", std::move(payload), run . refresh);
            }

        std::vector <std::uint8_t> read_source_snapshot_file(fs::path const & path)
            {
            constexpr std::uint64_t maximum = 1ULL << 30;
            std::ifstream           file(path, std::ios::binary | std::ios::ate);
            auto const              length = file . tellg();
            if (length < 0 || static_cast <std::uint64_t>(length) > maximum)
                {
                throw std::runtime_error("Managed source file is missing or exceeds the importer limit: " + path_text(path));
                }
            std::vector <std::uint8_t> bytes(static_cast <std::size_t>(length));
            if (file . seekg(0) . fail() ||
                file . read(reinterpret_cast <char *>(bytes . data()), static_cast <std::streamsize>(bytes . size())) . fail() ||
                file . peek() != std::char_traits <char>::eof() || file . bad())
                {
                throw std::runtime_error("Managed source changed while copying: " + path_text(path));
                }
            return bytes;
            }

        void ensure_plain_directory(fs::path const & directory)
            {
            if (auto const status = GetFileAttributesW(directory . c_str()); status != INVALID_FILE_ATTRIBUTES)
                {
                if ((status & FILE_ATTRIBUTE_DIRECTORY) == 0U || (status & FILE_ATTRIBUTE_REPARSE_POINT) != 0U)
                    {
                    throw std::runtime_error("A managed source directory is a link or a file: " + path_text(directory));
                    }
                }
            else if (!fs::create_directory(directory))
                {
                throw std::runtime_error("Could not create a managed source directory: " + path_text(directory));
                }
            }

        fs::path managed_import_root(NativeImportSource const & source, fs::path const & project_root, AssetId const group)
            {
            if (project_root . empty())
                {
                throw std::invalid_argument("Save or open a project before importing a managed source.");
                }
            return fs::canonical(project_root) / L"Sources" / L"Imports" / asset_id_string(group) / source . fingerprint;
            }

        fs::path managed_import_parent(NativeImportSource const & source, fs::path location)
            {
            std::size_t depth = 0U;
            for (auto const & file : source . files)
                {
                std::size_t parents = 0U;
                for (auto const & part : file . path)
                    {
                    if (part != L"..")
                        {
                        break;
                        }
                    ++parents;
                    }
                depth = (std::max)(depth, parents);
                }
            // Relative references can traverse a parent's directories. Give them room inside the snapshot.
            for (std::size_t i = 0U; i < depth; ++i)
                {
                location /= L"Source";
                }
            return location;
            }

        void copy_managed_source(
                NativeImportSource const & source,
                fs::path const &           project_root,
                fs::path const &           snapshot_root,
                fs::path const &           destination
                )
            {
            auto const root = fs::canonical(project_root);
            for (auto const & file : source . files)
                {
                auto const target   = (destination / file . path) . lexically_normal();
                auto const location = target . lexically_relative(snapshot_root);
                auto const relative = target . lexically_relative(root);
                if (file . path . has_root_path() || location . empty() || location . has_root_path() || *location . begin() == L".." ||
                    relative . empty() || relative . has_root_path() || *relative . begin() != L"Sources")
                    {
                    throw std::runtime_error("A managed source escaped its project snapshot.");
                    }
                auto parent = root;
                for (auto const & part : relative . parent_path())
                    {
                    parent /= part;
                    ensure_plain_directory(parent);
                    }
                if (auto const status = GetFileAttributesW(target . c_str()); status != INVALID_FILE_ATTRIBUTES)
                    {
                    if ((status & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0U ||
                        hash_asset_bytes(read_source_snapshot_file(target)) != file . fingerprint)
                        {
                        throw std::runtime_error("Existing managed source snapshot has different data: " + path_text(target));
                        }
                    continue;
                    }
                auto const bytes = read_source_snapshot_file(source . path . parent_path() / file . path);
                if (hash_asset_bytes(bytes) != file . fingerprint)
                    {
                    throw std::runtime_error("Source changed while importing: " + path_text(source . path . parent_path() / file . path));
                    }
                platform::write_atomic_file(
                                            target,
                                            [&](std::ostream & output)
                                                {
                                                static_cast <void>(output . write(
                                                             reinterpret_cast <char const *>(bytes . data()),
                                                             static_cast <std::streamsize>(bytes . size())
                                                            ));
                                                }
                                           );
                }
            }

        std::unordered_set <std::string> source_objects(GltfAsset const & gltf)
            {
            std::unordered_set <std::string> objects{"prefab"};
            for (auto const & mesh : gltf . mesh_sources)
                {
                if (mesh . primitives . empty())
                    {
                    continue;
                    }
                static_cast <void>(objects . insert("mesh:" + mesh . key));
                for (auto const primitive : mesh . primitives)
                    {
                    static_cast <void>(objects . insert("material:" + gltf . material_sources . at(primitive) . key));
                    }
                }
            for (auto const & image : gltf . images)
                {
                static_cast <void>(objects . insert("texture:" + image . key));
                }
            return objects;
            }
        } // namespace

    AssetPayload read_texture_source(fs::path const & source, AssetKind const kind)
        {
        return decode_texture_source(read_texture_bytes(source), kind);
        }

    AssetId import_texture_asset(AssetDatabase & database, fs::path const & input, AssetPayload payload, bool const reimport)
        {
        ImportRun run{.source = fs::weakly_canonical(fs::absolute(input)), .refresh = reimport};
        return import_image_source(database, std::move(payload), run);
        }

    NativeImportSource read_native_import(fs::path const & input, AssetKind kind, bool const managed)
        {
        NativeImportSource source{};
        source . path = fs::weakly_canonical(fs::absolute(input));
        std::map <fs::path, std::string> files;
        auto const                       observe = [&](fs::path const & path, std::span <std::uint8_t const> bytes)
            {
            auto const fingerprint = hash_asset_bytes(bytes);
            if (auto const [entry, added] = files . emplace(path, fingerprint); !added && entry -> second != fingerprint)
                {
                throw std::runtime_error("A source file changed during import: " + path_text(path));
                }
            };
        auto const extension = source . path . extension() . wstring();
        if (_wcsicmp(extension . c_str(), L".gltf") == 0 || _wcsicmp(extension . c_str(), L".glb") == 0)
            {
            source . payload = load_gltf(source . path, observe, managed);
            }
        else
            {
            if (_wcsicmp(extension . c_str(), L".hdr") == 0)
                {
                kind = AssetKind::EnvironmentTexture;
                }
            else if (kind == AssetKind::StaticMesh)
                {
                kind = AssetKind::Texture2D;
                }
            auto bytes = read_texture_bytes(source . path);
            observe(source . path . filename(), bytes);
            source . payload = decode_texture_source(std::move(bytes), kind);
            }
        std::string manifest;
        for (auto const & [path, hash] : files)
            {
            auto const name = path_text(path);
            manifest . append(std::to_string(name . size())) . append(" ") . append(name) . append(" ") . append(hash) . push_back('\n');
            source . files . push_back({.path = path, .fingerprint = hash});
            }
        source . fingerprint = hash_text(manifest);
        return source;
        }

    NativeImportResult apply_native_import(AssetDatabase & database, NativeImportSource source, NativeImportOptions const & options)
        {
        auto const * selected = options . existing ? database . find(options . existing) : nullptr;
        if (options . existing && (selected == nullptr || selected -> source . empty()))
            {
            throw std::invalid_argument("Select an asset with an import source.");
            }
        auto const * gltf               = std::get_if <GltfAsset>(&source . payload);
        auto const   importer           = gltf != nullptr ? gltf_importer : image_importer;
        auto const   assets_from_source = [&](AssetRecord const & record)
            {
            return same_path(record . source, source . path) ||
                   (record . import_provenance && same_path(record . import_provenance -> original_source, source . path));
            };
        if (selected == nullptr)
            {
            auto const assets = database . records();
            if (auto const found = std::ranges::find_if(assets, assets_from_source); found != assets . end())
                {
                selected = &*found;
                }
            }
        if (selected != nullptr && !options . relink && !assets_from_source(*selected))
            {
            throw std::invalid_argument("Use Relink source to change the import locator.");
            }
        if (selected != nullptr)
            {
            auto const selected_is_gltf = selected -> kind() == AssetKind::StaticMesh || selected -> kind() == AssetKind::Material ||
                                          selected -> kind() == AssetKind::Composition || selected -> source_key . starts_with("texture:");
            if (selected_is_gltf != (gltf != nullptr))
                {
                throw std::invalid_argument("The new source must use the original importer.");
                }
            if (gltf == nullptr && std::get <AssetPayload>(source . payload) . index() != static_cast <std::size_t>(selected -> kind()))
                {
                throw std::invalid_argument("The new source must match the imported texture type.");
                }
            }
        auto const old           = selected != nullptr ? selected -> import_provenance : std::nullopt;
        auto const group         = old ? old -> group : new_asset_id();
        auto const mode          = options . mode . value_or(old ? old -> mode : ImportSourceMode::Standalone);
        auto const original      = selected != nullptr && old . has_value() && !options . relink ? old -> original_source : source . path;
        auto const managed       = mode == ImportSourceMode::Managed;
        bool const reuse_managed = managed && selected != nullptr && old . has_value() && old -> mode == ImportSourceMode::Managed &&
                                   old -> fingerprint == source . fingerprint && same_path(selected -> source, source . path) && !options .
                                   relink;
        auto const managed_root = managed && !reuse_managed ? managed_import_root(source, options . project_root, group) : fs::path{};
        auto const parent       = managed_root . empty() ? source . path . parent_path() : managed_import_parent(source, managed_root);
        auto const effective    = parent / source . path . filename();
        auto const members      = [&](AssetRecord const & record)
            {
            if (record . import_provenance)
                {
                return record . import_provenance -> group == group;
                }
            return selected != nullptr && same_path(record . source, selected -> source);
            };
        if (selected != nullptr)
            {
            for (auto const & record : database . records())
                {
                if (!members(record) && (same_path(record . source, effective) || assets_from_source(record)))
                    {
                    throw std::invalid_argument("Another import group already owns the requested source.");
                    }
                }
            }

        ImportRun run{
                .source     = effective,
                .provenance = ImportProvenance{
                .group               = group,
                .importer            = importer,
                .fingerprint         = source . fingerprint,
                .original_source     = original,
                .mode                = mode,
                .allow_index_matches = options . allow_index_matches || (old && old -> allow_index_matches)
                },
                .refresh = options . refresh || options . existing || options . relink
                };

        auto               staged = database;
        NativeImportResult result;
        auto const         keys = gltf != nullptr ?
                              source_objects(*gltf) :
                              std::unordered_set <std::string>{
                              std::holds_alternative <Texture2DAsset>(std::get <AssetPayload>(source . payload)) ?
                                  "texture" :
                                  "environment"
                              };
        if (options . relink && std::ranges::none_of(
                                                     database . records(),
                                                     [&](AssetRecord const & record)
                                                         {
                                                         return members(record) && record . source_key != "prefab" && keys . contains(
                                                                     record . source_key
                                                                    );
                                                         }
                                                    ))
            {
            throw std::invalid_argument("The relink source has no matching objects in this import group.");
            }
        for (auto const & record : database . records())
            {
            if (!members(record))
                {
                continue;
                }
            if (!keys . contains(record . source_key))
                {
                result . diagnostics . push_back("Source object missing, retained " + record . name + " (" + record . source_key + ").");
                }
            if (!same_path(effective, record . source))
                {
                auto moved = record . import_provenance . value_or(*run . provenance);
                if (!record . import_provenance . has_value())
                    {
                    moved . fingerprint . clear();
                    }
                moved . original_source = original;
                moved . mode            = mode;
                staged . set_import_source(record . id, effective, std::move(moved));
                }
            }
        if (gltf != nullptr)
            {
            auto const meshes        = import_gltf_meshes(staged, *gltf, run);
            auto       incoming      = build_gltf_composition(source . path, *gltf, meshes);
            auto const incoming_hash = graph_fingerprint(incoming . graph);
            if (auto const * record = staged . find(effective, "prefab"))
                {
                auto const * current = record -> get <CompositionAsset>();
                if (current == nullptr)
                    {
                    throw std::runtime_error("The model import group has an invalid Blueprint.");
                    }
                auto const prior_hash   = record -> import_provenance ? record -> import_provenance -> imported_graph : std::string{};
                auto       next         = *run . provenance;
                next . imported_graph   = prior_hash;
                result . asset          = record -> id;
                incoming . role         = current -> role;
                auto const current_hash = graph_fingerprint(current -> graph);
                if (!run . refresh)
                    {
                    // Keep the user-authored definition during repeat placement from an existing source.
                    result . asset = record -> id;
                    }
                else if (incoming_hash == current_hash)
                    {
                    next . imported_graph = incoming_hash;
                    }
                else if (prior_hash . empty() || prior_hash != current_hash || !run . ambiguous . empty())
                    {
                    result . replace_hierarchy = ImportHierarchyReplacement{
                            .asset = record -> id,
                            .composition = std::move(incoming),
                            .expected_graph = current_hash,
                            .expected_source = source . fingerprint
                            };
                    }
                else
                    {
                    staged . replace(record -> id, std::move(incoming));
                    next . imported_graph = incoming_hash;
                    }
                if (run . refresh)
                    {
                    staged . set_import_source(result . asset, effective, std::move(next));
                    }
                }
            else
                {
                result . asset = store(
                                       staged,
                                       run,
                                       "prefab",
                                       utf8_stem(source . path),
                                       L"Blueprints",
                                       std::move(incoming),
                                       false,
                                       incoming_hash
                                      );
                }
            }
        else
            {
            result . asset = import_image_source(staged, std::get <AssetPayload>(std::move(source . payload)), run);
            }
        std::vector <std::string> ambiguous(run . ambiguous . begin(), run . ambiguous . end());
        std::ranges::sort(ambiguous);
        for (auto const & key : ambiguous)
            {
            result . diagnostics . push_back("Index-only source match may be ambiguous, retained authored assignment for " + key + ".");
            }
        staged . validate();
        if (!managed_root . empty())
            {
            copy_managed_source(source, options . project_root, managed_root, parent);
            }
        database = std::move(staged);
        return result;
        }

    void replace_imported_hierarchy(AssetDatabase & database, ImportHierarchyReplacement replacement)
        {
        auto const * record = database . find(replacement . asset);
        if (record == nullptr || !record -> import_provenance . has_value())
            {
            throw std::invalid_argument("The imported Blueprint is unavailable.");
            }
        auto const * composition = record -> get <CompositionAsset>();
        if (composition == nullptr || graph_fingerprint(composition -> graph) != replacement . expected_graph ||
            record -> import_provenance -> fingerprint != replacement . expected_source)
            {
            throw std::invalid_argument("The Blueprint changed after the replacement was prepared.");
            }
        auto staged                 = database;
        auto provenance             = *record -> import_provenance;
        provenance . imported_graph = graph_fingerprint(replacement . composition . graph);
        staged . replace(replacement . asset, std::move(replacement . composition));
        staged . set_import_source(replacement . asset, record -> source, std::move(provenance));
        database = std::move(staged);
        }
    } // namespace tajs::assets
