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

        std::string path_text(const fs::path & path)
            {
            const auto text = path . generic_u8string();
            return {reinterpret_cast <const char *>(text . data()), text . size()};
            }

        std::string hash_text(std::string_view text)
            {
            return hash_asset_bytes({reinterpret_cast <const std::uint8_t *>(text . data()), text . size()});
            }

        std::string graph_fingerprint(std::string_view graph)
            {
            return hash_text(scene::encode_native_graph(scene::decode_native_graph(graph)));
            }

        bool same_path(const fs::path & left, const fs::path & right)
            {
            return _wcsicmp(left . c_str(), right . c_str()) == 0;
            }

        struct ImportRun
            {
            fs::path                         source;
            std::optional <ImportProvenance> provenance{};
            bool                             refresh = false;
            std::unordered_set <std::string> ambiguous{};

            bool preserve_existing(const std::optional <ImportProvenance> & previous, std::string_view key)
                {
                if (!provenance || provenance -> allow_index_matches || key . find(":index:") == key . npos ||
                    (previous && previous -> fingerprint == provenance -> fingerprint))
                    return false;
                ambiguous . emplace(key);
                return true;
                }
            };

        std::string utf8_stem(const std::filesystem::path & path)
            {
            const auto text = path . stem() . u8string();
            return {reinterpret_cast <const char *>(text . data()), text . size()};
            }

        std::string clean_import_name(std::string name)
            {
            for (auto & character : name)
                {
                if (static_cast <unsigned char>(character) < 32U || std::string_view(R"(<>:"/\|?*)") . contains(character))
                    character = '_';
                }
            return name . empty() ? "Imported" : name;
            }

        AssetId store(
                AssetDatabase &               database,
                const ImportRun &             run,
                std::string                   key,
                std::string                   name,
                const std::filesystem::path & folder,
                AssetPayload                  payload,
                bool                          refresh,
                std::string                   imported_graph = {}
                )
            {
            auto provenance = run . provenance;
            if (provenance)
                provenance -> imported_graph = std::move(imported_graph);
            if (const auto * record = database . find(run . source, key))
                {
                const auto id = record -> id;
                if (refresh)
                    database . replace(id, std::move(payload));
                if (provenance)
                    database . set_import_source(id, run . source, std::move(*provenance));
                return id;
                }
            name                  = clean_import_name(std::move(name));
            std::string candidate = name;
            for (unsigned suffix = 2U; std::ranges::any_of(
                                                          database . records(),
                                                          [&](const auto & entry)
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
                bool            refresh
                )
            {
            if (const auto * record = database . find(run . source, key))
                {
                if (!refresh || run . preserve_existing(record -> import_provenance, key))
                    return record -> id;
                if (const auto * previous = record -> get <Texture2DAsset>())
                    {
                    texture . color_space   = previous -> color_space;
                    texture . compression   = previous -> compression;
                    texture . generate_mips = previous -> generate_mips;
                    }
                }
            if (texture . extent . width == 0U)
                {
                const auto extent = platform::texture_image_dimensions(texture . image -> encoded);
                texture . extent  = {extent . width, extent . height};
                }
            return store(database, run, std::move(key), std::move(name), L"Textures", std::move(texture), refresh);
            }

        std::vector <std::uint8_t> read_texture_bytes(const std::filesystem::path & source)
            {
            constexpr std::uint64_t maximum = 256ull * 1024U * 1024U;
            std::ifstream           file(source, std::ios::binary | std::ios::ate);
            const auto              length = file . tellg();
            if (length <= 0 || static_cast <std::uint64_t>(length) > maximum)
                {
                throw std::runtime_error("Texture source must be readable and within the 256 MiB import limit.");
                }
            std::vector <std::uint8_t> bytes(static_cast <std::size_t>(length));
            file . seekg(0);
            if (!file . read(reinterpret_cast <char *>(bytes . data()), static_cast <std::streamsize>(bytes . size())))
                {
                throw std::runtime_error("Could not read the entire texture source.");
                }
            return bytes;
            }
        } // namespace

    namespace
        {
        std::vector <AssetId> import_gltf_meshes(AssetDatabase & staged, const GltfAsset & gltf, ImportRun & run)
            {
            std::unordered_map <const ImageAsset *, AssetId> images;
            for (const auto & image : gltf . images)
                {
                const auto id = import_image(
                                             staged,
                                             run,
                                             "texture:" + image . key,
                                             image . name,
                                             Texture2DAsset{image . image},
                                             run . refresh
                                            );
                images . emplace(image . image . get(), id);
                }
            const auto default_material = [&](std::size_t index)
                {
                const auto & identity = gltf . material_sources . at(index);
                const auto   key      = "material:" + identity . key;
                if (const auto * record = staged . find(run . source, key))
                    {
                    if (!run . refresh || run . preserve_existing(record -> import_provenance, key))
                        return record -> id;
                    const auto id = record -> id;
                    if (run . provenance)
                        staged . set_import_source(id, run . source, *run . provenance);
                    return id;
                    }
                if (!identity . surface)
                    throw std::invalid_argument("The imported primitive is missing its material data.");
                MaterialAsset material{.surface = *identity . surface, .textures = {}};
                for (std::size_t slot = 0U; slot < material . textures . size(); ++slot)
                    {
                    const auto property = static_cast <scene::MaterialProperty>(
                        static_cast <unsigned>(scene::MaterialProperty::BaseColorTexture) + slot);
                    const auto & binding = scene::material_texture(material . surface, property);
                    if (binding . image)
                        {
                        material . textures[slot] = {
                                images . at(binding . image . get()),
                                binding . texcoord,
                                binding . address_u,
                                binding . address_v
                                };
                        scene::material_detail::set_texture_binding(material . surface, property, {});
                        }
                    }
                return store(staged, run, key, identity . name, L"Materials", std::move(material), false);
                };

            std::vector <AssetId> imported(gltf . mesh_sources . size());
            for (std::size_t i = 0U; i < imported . size(); ++i)
                {
                const auto & entry = gltf . mesh_sources[i];
                if (entry . primitives . empty())
                    continue;
                const auto   source_key = "mesh:" + entry . key;
                const auto * previous   = staged . find(run . source, source_key);
                if (previous && (!run . refresh || run . preserve_existing(previous -> import_provenance, source_key)))
                    {
                    imported[i] = previous -> id;
                    continue;
                    }
                // Retain the old payload while dependent material insertion can grow the registry.
                const auto   old_payload     = previous != nullptr ? previous -> payload_data() : nullptr;
                const auto * old_mesh        = old_payload ? std::get_if <StaticMeshAsset>(old_payload . get()) : nullptr;
                const auto   previous_import = previous != nullptr ? previous -> import_provenance : std::nullopt;
                // Reimport replaces source geometry while retaining native slot edits and collision policy.
                auto         mesh            = old_mesh != nullptr ? *old_mesh : StaticMeshAsset{};
                mesh . primitives . clear();
                mesh . primitives . reserve(entry . primitives . size());
                std::unordered_map <std::string_view, unsigned> slots;
                for (const auto index : entry . primitives)
                    {
                    const auto & identity         = gltf . material_sources . at(index);
                    const auto   [slot, inserted] = slots . try_emplace(identity . key, static_cast <unsigned>(mesh . slots . size()));
                    if (inserted)
                        {
                        if (old_mesh && std::ranges::contains(old_mesh -> slots, identity . key, &MaterialSlot::source_key))
                            {
                            run . preserve_existing(previous_import, "material:" + identity . key);
                            }
                        auto name = clean_import_name(identity . name);
                        auto old  = std::ranges::find(mesh . slots, identity . key, &MaterialSlot::source_key);
                        if (old == mesh . slots . end())
                            {
                            old = std::ranges::find_if(
                                                       mesh . slots,
                                                       [&](const auto & candidate)
                                                           {
                                                           return candidate . source_key . empty() && candidate . name == name;
                                                           }
                                                      );
                            }
                        if (old != mesh . slots . end())
                            {
                            slot -> second = static_cast <unsigned>(old - mesh . slots . begin());
                            if (old -> id . empty())
                                old -> id = old -> name;
                            old -> source_key = identity . key;
                            }
                        else
                            {
                            const auto base_name = name;
                            for (unsigned suffix = 2U; std::ranges::find(mesh . slots, name, &MaterialSlot::name) != mesh . slots . end(); ++
                                 suffix)
                                {
                                name = base_name + " " + std::to_string(suffix);
                                }
                            mesh . slots . push_back(
                                                     {
                                                     std::move(name),
                                                     default_material(index),
                                                     asset_id_string(new_asset_id()),
                                                     identity . key
                                                     }
                                                    );
                            }
                        }
                    const auto & geometry = gltf . meshes . at(index);
                    mesh . primitives . push_back({mesh . weld_vertices ? weld_mesh_vertices(*geometry) : geometry, slot -> second});
                    }
                imported[i] = store(staged, run, source_key, entry . name, L"Meshes", std::move(mesh), run . refresh);
                }
            return imported;
            }

        CompositionAsset build_gltf_composition(const fs::path & input, const GltfAsset & gltf, const std::vector <AssetId> & meshes)
            {
            scene::LevelDocument definition;
            scene::SceneObject   root;
            root . name        = clean_import_name(utf8_stem(input));
            root . id          = scene::allocate_entity_id(definition);
            const auto root_id = root . id;
            definition . objects . push_back(std::move(root));
            definition . objects . reserve(gltf . nodes . size() + 1U);
            std::vector <scene::EntityId> ids;
            ids . reserve(gltf . nodes . size());
            for (const auto & node : gltf . nodes)
                {
                const auto parent = node . parent ? ids . at(*node . parent) : root_id;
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
                entity . local_basis . _41 = entity . local_basis . _42 = entity . local_basis . _43 = 0.0f;
                }
            return scene::capture_composition(definition, root_id);
            }
        } // namespace

    std::vector <AssetId> import_gltf_assets(
            AssetDatabase &   database,
            const fs::path &  input,
            const GltfAsset & gltf,
            bool              reimport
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
            const fs::path &  input,
            const GltfAsset & gltf,
            bool              reimport
            )
        {
        auto       staged = database;
        ImportRun  run{.source = fs::weakly_canonical(fs::absolute(input)), .refresh = reimport};
        const auto meshes = import_gltf_meshes(staged, gltf, run);
        const auto result = store(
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
        AssetPayload decode_texture_source(std::vector <std::uint8_t> bytes, AssetKind kind)
            {
            if (kind == AssetKind::EnvironmentTexture)
                {
                static_cast <void>(platform::decode_radiance_hdr(bytes));
                return EnvironmentTextureAsset{std::move(bytes)};
                }
            if (kind != AssetKind::Texture2D)
                throw std::invalid_argument("Expected a texture asset kind.");
            static_cast <void>(platform::decode_texture_image(bytes, 1U));
            const auto extent = platform::texture_image_dimensions(bytes);
            return Texture2DAsset{
                    .image  = std::make_shared <const ImageAsset>(ImageAsset{std::move(bytes)}),
                    .extent = {extent . width, extent . height}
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
                throw std::invalid_argument("Expected a texture payload.");
            return store(database, run, "environment", std::move(name), L"Environments", std::move(payload), run . refresh);
            }

        std::vector <std::uint8_t> read_source_snapshot_file(const fs::path & path)
            {
            constexpr std::uint64_t maximum = 1ull << 30;
            std::ifstream           file(path, std::ios::binary | std::ios::ate);
            const auto              length = file . tellg();
            if (length < 0 || static_cast <std::uint64_t>(length) > maximum)
                {
                throw std::runtime_error("Managed source file is missing or exceeds the importer limit: " + path_text(path));
                }
            std::vector <std::uint8_t> bytes(static_cast <std::size_t>(length));
            file . seekg(0);
            if (!file . read(reinterpret_cast <char *>(bytes . data()), static_cast <std::streamsize>(bytes . size())))
                {
                throw std::runtime_error("Managed source changed while copying: " + path_text(path));
                }
            return bytes;
            }

        void ensure_plain_directory(const fs::path & directory)
            {
            const auto status = GetFileAttributesW(directory . c_str());
            if (status != INVALID_FILE_ATTRIBUTES)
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

        fs::path managed_import_root(const NativeImportSource & source, const fs::path & project_root, AssetId group)
            {
            if (project_root . empty())
                throw std::invalid_argument("Save or open a project before importing a managed source.");
            return fs::canonical(project_root) / L"Sources" / L"Imports" / asset_id_string(group) / source . fingerprint;
            }

        fs::path managed_import_parent(const NativeImportSource & source, fs::path location)
            {
            std::size_t depth = 0U;
            for (const auto & file : source . files)
                {
                std::size_t parents = 0U;
                for (const auto & part : file . path)
                    {
                    if (part != L"..")
                        break;
                    ++parents;
                    }
                depth = (std::max)(depth, parents);
                }
            // Relative references can traverse a parent's directories. Give them room inside the snapshot.
            for (std::size_t i = 0U; i < depth; ++i)
                location /= L"Source";
            return location;
            }

        void copy_managed_source(
                const NativeImportSource & source,
                const fs::path &           project_root,
                const fs::path &           snapshot_root,
                const fs::path &           destination
                )
            {
            const auto root = fs::canonical(project_root);
            for (const auto & file : source . files)
                {
                const auto target   = (destination / file . path) . lexically_normal();
                const auto location = target . lexically_relative(snapshot_root);
                const auto relative = target . lexically_relative(root);
                if (file . path . has_root_path() || location . empty() || location . has_root_path() || *location . begin() == L".." ||
                    relative . empty() || relative . has_root_path() || *relative . begin() != L"Sources")
                    {
                    throw std::runtime_error("A managed source escaped its project snapshot.");
                    }
                auto parent = root;
                for (const auto & part : relative . parent_path())
                    {
                    parent /= part;
                    ensure_plain_directory(parent);
                    }
                const auto status = GetFileAttributesW(target . c_str());
                if (status != INVALID_FILE_ATTRIBUTES)
                    {
                    if ((status & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) != 0U ||
                        hash_asset_bytes(read_source_snapshot_file(target)) != file . fingerprint)
                        {
                        throw std::runtime_error("Existing managed source snapshot has different data: " + path_text(target));
                        }
                    continue;
                    }
                const auto bytes = read_source_snapshot_file(source . path . parent_path() / file . path);
                if (hash_asset_bytes(bytes) != file . fingerprint)
                    {
                    throw std::runtime_error("Source changed while importing: " + path_text(source . path . parent_path() / file . path));
                    }
                platform::write_atomic_file(
                                            target,
                                            [&](std::ostream & file)
                                                {
                                                file . write(
                                                             reinterpret_cast <const char *>(bytes . data()),
                                                             static_cast <std::streamsize>(bytes . size())
                                                            );
                                                }
                                           );
                }
            }

        std::unordered_set <std::string> source_objects(const GltfAsset & gltf)
            {
            std::unordered_set <std::string> objects{"prefab"};
            for (const auto & mesh : gltf . mesh_sources)
                {
                if (mesh . primitives . empty())
                    continue;
                objects . insert("mesh:" + mesh . key);
                for (const auto primitive : mesh . primitives)
                    {
                    objects . insert("material:" + gltf . material_sources . at(primitive) . key);
                    }
                }
            for (const auto & image : gltf . images)
                objects . insert("texture:" + image . key);
            return objects;
            }
        } // namespace

    AssetPayload read_texture_source(const fs::path & source, AssetKind kind)
        {
        return decode_texture_source(read_texture_bytes(source), kind);
        }

    AssetId import_texture_asset(AssetDatabase & database, const fs::path & input, AssetPayload payload, bool reimport)
        {
        ImportRun run{.source = fs::weakly_canonical(fs::absolute(input)), .refresh = reimport};
        return import_image_source(database, std::move(payload), run);
        }

    NativeImportSource read_native_import(const fs::path & input, AssetKind kind, bool managed)
        {
        NativeImportSource source{};
        source . path = fs::weakly_canonical(fs::absolute(input));
        std::map <fs::path, std::string> files;
        const auto                       observe = [&](const fs::path & path, std::span <const std::uint8_t> bytes)
            {
            const auto fingerprint    = hash_asset_bytes(bytes);
            const auto [entry, added] = files . emplace(path, fingerprint);
            if (!added && entry -> second != fingerprint)
                {
                throw std::runtime_error("A source file changed during import: " + path_text(path));
                }
            };
        const auto extension = source . path . extension() . wstring();
        if (_wcsicmp(extension . c_str(), L".gltf") == 0 || _wcsicmp(extension . c_str(), L".glb") == 0)
            {
            source . payload = load_gltf(source . path, observe, managed);
            }
        else
            {
            if (_wcsicmp(extension . c_str(), L".hdr") == 0)
                kind = AssetKind::EnvironmentTexture;
            else if (kind == AssetKind::StaticMesh)
                kind = AssetKind::Texture2D;
            auto bytes = read_texture_bytes(source . path);
            observe(source . path . filename(), bytes);
            source . payload = decode_texture_source(std::move(bytes), kind);
            }
        std::string manifest;
        for (const auto & [path, hash] : files)
            {
            const auto name = path_text(path);
            manifest        += std::to_string(name . size()) + " " + name + " " + hash + '\n';
            source . files . push_back({path, hash});
            }
        source . fingerprint = hash_text(manifest);
        return source;
        }

    NativeImportResult apply_native_import(AssetDatabase & database, NativeImportSource source, const NativeImportOptions & options)
        {
        const auto * selected = options . existing ? database . find(options . existing) : nullptr;
        if (options . existing && (selected == nullptr || selected -> source . empty()))
            {
            throw std::invalid_argument("Select an asset with an import source.");
            }
        const auto * gltf               = std::get_if <GltfAsset>(&source . payload);
        const auto   importer           = gltf != nullptr ? gltf_importer : image_importer;
        const auto   assets_from_source = [&](const AssetRecord & record)
            {
            return same_path(record . source, source . path) ||
                   (record . import_provenance && same_path(record . import_provenance -> original_source, source . path));
            };
        if (selected == nullptr)
            {
            const auto assets = database . records();
            const auto found  = std::ranges::find_if(assets, assets_from_source);
            if (found != assets . end())
                selected = &*found;
            }
        if (selected && !options . relink && !assets_from_source(*selected))
            {
            throw std::invalid_argument("Use Relink source to change the import locator.");
            }
        if (selected)
            {
            const auto selected_is_gltf = selected -> kind() == AssetKind::StaticMesh || selected -> kind() == AssetKind::Material ||
                                          selected -> kind() == AssetKind::Composition || selected -> source_key . starts_with("texture:");
            if (selected_is_gltf != (gltf != nullptr))
                throw std::invalid_argument("The new source must use the original importer.");
            if (gltf == nullptr && std::get <AssetPayload>(source . payload) . index() != static_cast <std::size_t>(selected -> kind()))
                {
                throw std::invalid_argument("The new source must match the imported texture type.");
                }
            }
        const auto old           = selected != nullptr ? selected -> import_provenance : std::nullopt;
        const auto group         = old ? old -> group : new_asset_id();
        const auto mode          = options . mode . value_or(old ? old -> mode : ImportSourceMode::Standalone);
        const auto original      = selected && old && !options . relink ? old -> original_source : source . path;
        const auto managed       = mode == ImportSourceMode::Managed;
        const bool reuse_managed = managed && selected && old && old -> mode == ImportSourceMode::Managed &&
                                   old -> fingerprint == source . fingerprint && same_path(selected -> source, source . path) && !options .
                                   relink;
        const auto managed_root = managed && !reuse_managed ? managed_import_root(source, options . project_root, group) : fs::path{};
        const auto parent       = managed_root . empty() ? source . path . parent_path() : managed_import_parent(source, managed_root);
        const auto effective    = parent / source . path . filename();
        const auto members      = [&](const AssetRecord & record)
            {
            if (record . import_provenance)
                return record . import_provenance -> group == group;
            return selected && same_path(record . source, selected -> source);
            };
        if (selected)
            {
            for (const auto & record : database . records())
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
        const auto         keys = gltf != nullptr ?
                              source_objects(*gltf) :
                              std::unordered_set <std::string>{
                              std::holds_alternative <Texture2DAsset>(std::get <AssetPayload>(source . payload)) ?
                                  "texture" :
                                  "environment"
                              };
        if (options . relink && std::ranges::none_of(
                                                     database . records(),
                                                     [&](const AssetRecord & record)
                                                         {
                                                         return members(record) && record . source_key != "prefab" && keys . contains(
                                                                     record . source_key
                                                                    );
                                                         }
                                                    ))
            {
            throw std::invalid_argument("The relink source has no matching objects in this import group.");
            }
        for (const auto & record : database . records())
            {
            if (!members(record))
                continue;
            if (!keys . contains(record . source_key))
                {
                result . diagnostics . push_back("Source object missing, retained " + record . name + " (" + record . source_key + ").");
                }
            if (!same_path(effective, record . source))
                {
                auto moved = record . import_provenance . value_or(*run . provenance);
                if (!record . import_provenance)
                    moved . fingerprint . clear();
                moved . original_source = original;
                moved . mode            = mode;
                staged . set_import_source(record . id, effective, std::move(moved));
                }
            }
        if (gltf)
            {
            const auto meshes        = import_gltf_meshes(staged, *gltf, run);
            auto       incoming      = build_gltf_composition(source . path, *gltf, meshes);
            const auto incoming_hash = graph_fingerprint(incoming . graph);
            if (const auto * record = staged . find(effective, "prefab"))
                {
                const auto * current = record -> get <CompositionAsset>();
                if (current == nullptr)
                    throw std::runtime_error("The model import group has an invalid Blueprint.");
                const auto prior_hash   = record -> import_provenance ? record -> import_provenance -> imported_graph : std::string{};
                auto       next         = *run . provenance;
                next . imported_graph   = prior_hash;
                result . asset          = record -> id;
                incoming . role         = current -> role;
                const auto current_hash = graph_fingerprint(current -> graph);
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
                            record -> id,
                            std::move(incoming),
                            current_hash,
                            source . fingerprint
                            };
                    }
                else
                    {
                    staged . replace(record -> id, std::move(incoming));
                    next . imported_graph = incoming_hash;
                    }
                if (run . refresh)
                    staged . set_import_source(result . asset, effective, std::move(next));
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
        for (const auto & key : ambiguous)
            {
            result . diagnostics . push_back("Index-only source match may be ambiguous, retained authored assignment for " + key + ".");
            }
        staged . validate();
        if (!managed_root . empty())
            copy_managed_source(source, options . project_root, managed_root, parent);
        database = std::move(staged);
        return result;
        }

    void replace_imported_hierarchy(AssetDatabase & database, ImportHierarchyReplacement replacement)
        {
        const auto * record = database . find(replacement . asset);
        if (record == nullptr || !record -> import_provenance)
            throw std::invalid_argument("The imported Blueprint is unavailable.");
        const auto * composition = record -> get <CompositionAsset>();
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
