#include "engine/scene/native_project.h"

#include "engine/scene/components.h"
#include "engine/assets/native_import.h"
#include "engine/scene/evaluated_world.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cwchar>
#include <cmath>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <unordered_set>

namespace tajs::scene
    {
    namespace
        {
        using Json = nlohmann::json;
        namespace fs = std::filesystem;

        std::string read_document(fs::path const & path)
            {
            constexpr auto size_limit = 256ULL * 1024U * 1024U;
            std::ifstream  input(path, std::ios::binary | std::ios::ate);
            auto const     end = input . tellg();
            if (end < 0 || static_cast <std::uint64_t>(end) > size_limit)
                {
                throw std::runtime_error("Cannot read native document: " + path . string());
                }
            std::string text(static_cast <std::size_t>(end), '\0');
            if (input . seekg(0) . fail() || input . read(text . data(), static_cast <std::streamsize>(text . size())) . fail() ||
                input . peek() != std::char_traits <char>::eof() || input . bad())
                {
                throw std::runtime_error("Native document changed while reading: " + path . string());
                }
            return text;
            }

        bool contained_by(fs::path const & path, fs::path const & root)
            {
            return std::ranges::mismatch(
                                         root,
                                         path,
                                         [](fs::path const & left, fs::path const & right)
                                             {
                                             return _wcsicmp(left . c_str(), right . c_str()) == 0;
                                             }
                                        ) . in1 == root . end();
            }

        fs::path checked_level_path(fs::path const & path, fs::path const & root)
            {
            auto const absolute = fs::weakly_canonical(fs::absolute(path));
            if (!is_native_level(absolute) || !contained_by(absolute, root))
                {
                throw std::invalid_argument("A level must be a .tlevel file inside the project's configured Levels directory.");
                }
            return absolute;
            }

        std::optional <fs::path> descriptor_in(fs::path const & directory)
            {
            if (!fs::is_directory(directory))
                {
                return std::nullopt;
                }
            std::optional <fs::path> found;
            for (auto const & entry : fs::directory_iterator(directory))
                {
                if (!entry . is_regular_file() || !is_native_project(entry . path()))
                    {
                    continue;
                    }
                if (found)
                    {
                    throw std::runtime_error("More than one .tproject descriptor in a project directory.");
                    }
                found = entry . path();
                }
            return found;
            }

        std::string path_string(fs::path const & path)
            {
            auto const text = path . generic_u8string();
            return {text . begin(), text . end()};
            }

        fs::path content_path(std::string const & text)
            {
            auto path = fs::path(std::u8string(text . begin(), text . end()));
            if (path . empty() || path . has_root_path() || std::ranges::any_of(
                                                                                path,
                                                                                [](auto const & part)
                                                                                    {
                                                                                    return part . empty() || part == L"." || part == L".."
                                                                                           || part . native() . find_first_of(L"<>:\"|?*")
                                                                                           != std::wstring::npos;
                                                                                    }
                                                                               ))
                {
                throw std::invalid_argument("Content and Level roots must be relative project directories.");
                }
            auto const first = *path . begin();
            if (_wcsicmp(first . c_str(), L"Bulk") == 0 || _wcsicmp(first . c_str(), L"Sources") == 0 ||
                _wcsnicmp(first . c_str(), L".tajs", 5U) == 0)
                {
                throw std::invalid_argument("Content roots must be separate from project storage and source management.");
                }
            return path . make_preferred();
            }

        void normalize_layout(ProjectContentLayout & layout)
            {
            if (layout . content_roots . empty())
                {
                throw std::invalid_argument("Specify at least one project content root.");
                }
            for (auto & root : layout . content_roots)
                {
                root = content_path(path_string(root));
                }
            if (layout . levels_root . empty())
                {
                layout . levels_root = layout . content_roots . front() / L"Levels";
                }
            else
                {
                layout . levels_root = content_path(path_string(layout . levels_root));
                }
            if (std::ranges::none_of(
                                     layout . content_roots,
                                     [&](auto const & root)
                                         {
                                         return !contained_by(root, layout . levels_root) && contained_by(layout . levels_root, root);
                                         }
                                    ))
                {
                throw std::invalid_argument("The Levels root must be inside a content root.");
                }
            }

        NativeProjectDescriptor decode_project(std::string_view text)
            {
            auto const json = Json::parse(text);
            if (json . at("schema_version") != 1 || json . at("kind") != "project")
                {
                throw std::runtime_error("Unsupported native project schema.");
                }
            NativeProjectDescriptor descriptor{
                    .id = assets::parse_asset_id(json . at("id") . get <std::string>()),
                    .name = json . at("name") . get <std::string>(),
                    .startup_level = assets::parse_asset_id(json . at("startup_level") . get <std::string>()),
                     .render_settings = {},
                     .layout = {},
                    };
            if (!descriptor . id || !descriptor . startup_level || descriptor . name . find_first_not_of(" \t\r\n") == std::string::npos)
                {
                throw std::runtime_error("A project requires an identity, name, and startup level.");
                }
            if (auto const defaults = json . find("render_defaults"); defaults != json . end())
                {
                descriptor . render_settings . defaults = decode_render_settings(defaults -> dump());
                }
            if (auto const profiles = json . find("quality_profiles"); profiles != json . end())
                {
                if (!profiles -> is_object())
                    {
                    throw std::runtime_error("Project quality profiles must be an object.");
                    }
                for (auto const & [name, settings] : profiles -> items())
                    {
                    static_cast <void>(descriptor . render_settings . profiles . emplace(name, decode_render_settings(settings . dump())));
                    }
                }
            descriptor . render_settings . selected_profile = json . value("quality_profile", "");
            validate_project_render_settings(descriptor . render_settings);
            if (auto const content = json . find("content_roots"); content != json . end())
                {
                descriptor . layout . content_roots . clear();
                for (auto const & entry : content -> get <std::vector <std::string>>())
                    {
                    descriptor . layout . content_roots . push_back(content_path(entry));
                    }
                }
            if (auto const levels = json . find("levels_root"); levels != json . end())
                {
                descriptor . layout . levels_root = content_path(levels -> get <std::string>());
                }
            normalize_layout(descriptor . layout);
            return descriptor;
            }

        void write_render_settings(Json & json, ProjectRenderSettings const & settings)
            {
            validate_project_render_settings(settings);
            static_cast <void>(json . erase("render_defaults"));
            static_cast <void>(json . erase("quality_profiles"));
            static_cast <void>(json . erase("quality_profile"));
            if (settings . defaults . fields . any())
                {
                json["render_defaults"] = Json::parse(encode_render_settings(settings . defaults));
                }
            for (auto const & [name, layer] : settings . profiles)
                {
                json["quality_profiles"][name] = Json::parse(encode_render_settings(layer));
                }
            if (!settings . selected_profile . empty())
                {
                json["quality_profile"] = settings . selected_profile;
                }
            }

        std::string encode_project(NativeProjectDescriptor const & descriptor)
            {
            Json json{
                    {"schema_version", 1},
                    {"kind", "project"},
                    {"id", assets::asset_id_string(descriptor . id)},
                    {"name", descriptor . name},
                    {"startup_level", assets::asset_id_string(descriptor . startup_level)},
                    };
            write_render_settings(json, descriptor . render_settings);
            if (descriptor . layout . content_roots != std::vector <fs::path>{L"Content"})
                {
                auto roots = Json::array();
                for (auto const & root : descriptor . layout . content_roots)
                    {
                    roots . push_back(path_string(root));
                    }
                json["content_roots"] = std::move(roots);
                }
            if (descriptor . layout . levels_root != descriptor . layout . content_roots . front() / L"Levels")
                {
                json["levels_root"] = path_string(descriptor . layout . levels_root);
                }
            auto const text = json . dump(2) + '\n';
            static_cast <void>(decode_project(text));
            return text;
            }

        void publish_new_project(
                fs::path const &                           output,
                NativeProjectDescriptor const &            descriptor,
                std::span <assets::NativeAssetWrite const> asset_writes,
                std::vector <assets::NativeDocumentWrite>  documents
                )
            {
            auto const path = fs::weakly_canonical(fs::absolute(output));
            if (!is_native_project(path))
                {
                throw std::invalid_argument("Use a .tproject descriptor for the new project.");
                }
            static_cast <void>(fs::create_directories(path . parent_path()));
            if (descriptor_in(path . parent_path()))
                {
                throw std::runtime_error("The directory already contains a native project.");
                }
            assets::NativeAssetStore store(path . parent_path(), descriptor . layout . content_roots);
            documents . push_back({.path = path, .expected_contents = std::nullopt, .contents = encode_project(descriptor)});
            store . write(asset_writes, documents);
            }
        } // namespace

    bool is_native_project(fs::path const & path) { return _wcsicmp(path . extension() . c_str(), L".tproject") == 0; }
    bool is_native_level(fs::path const & path) { return _wcsicmp(path . extension() . c_str(), L".tlevel") == 0; }

    std::optional <fs::path> find_native_project(fs::path const & level)
        {
        auto directory = fs::weakly_canonical(fs::absolute(level)) . parent_path();
        for (;;)
            {
            if (auto descriptor = descriptor_in(directory))
                {
                return descriptor;
                }
            if (directory == directory . root_path())
                {
                return std::nullopt;
                }
            directory = directory . parent_path();
            }
        }

    NativeProject::OpenDescriptor NativeProject::open_descriptor(fs::path const & descriptor_path)
        {
        OpenDescriptor opened{};
        opened . path = fs::weakly_canonical(fs::absolute(descriptor_path));
        if (!is_native_project(opened . path))
            {
            throw std::invalid_argument("Expected a .tproject descriptor.");
            }
        assets::NativeAssetStore const journal(opened . path . parent_path(), {});
        journal . with_read_lock(
                                 [&]
                                     {
                                     opened . contents   = read_document(opened . path);
                                     opened . descriptor = decode_project(opened . contents);
                                     }
                                );
        return opened;
        }

    NativeProject::NativeProject(fs::path const & descriptor_path) : NativeProject(open_descriptor(descriptor_path)) {}

    NativeProject::NativeProject(OpenDescriptor opened)
        : path_(std::move(opened . path)),
          assets_(path_ . parent_path(), opened . descriptor . layout . content_roots),
          descriptor_(std::move(opened . descriptor)),
          descriptor_contents_(std::move(opened . contents)) {}

    fs::path NativeProject::levels_directory() const { return path_ . parent_path() / descriptor_ . layout . levels_root; }

    std::vector <NativeLevelEntry> NativeProject::levels() const
        {
        auto const                     root = levels_directory();
        std::vector <NativeLevelEntry> result;
        assets_ . with_read_lock(
                                 [&]
                                     {
                                     if (!fs::is_directory(root))
                                         {
                                         return;
                                         }
                                     if (fs::weakly_canonical(root) != root)
                                         {
                                         throw std::runtime_error("The Levels directory must be inside the project.");
                                         }
                                     std::unordered_set <assets::AssetId, assets::AssetIdHash> ids;
                                     for (auto cursor = fs::recursive_directory_iterator(root); cursor != fs::recursive_directory_iterator{}
                                          ; ++cursor)
                                         {
                                         auto const & entry = *cursor;
                                         if (entry . is_directory())
                                             {
                                             if (fs::weakly_canonical(entry . path()) != entry . path())
                                                 {
                                                 cursor . disable_recursion_pending();
                                                 }
                                             continue;
                                             }
                                         if (!entry . is_regular_file() || !is_native_level(entry . path()))
                                             {
                                             continue;
                                             }
                                         auto const path     = checked_level_path(entry . path(), root);
                                         auto       metadata = inspect_native_level(read_document(path));
                                         if (!ids . insert(metadata . id) . second)
                                             {
                                             throw std::runtime_error("Duplicate native level identity: " + path . string());
                                             }
                                         result . push_back({.metadata = std::move(metadata), .path = path});
                                         }
                                     }
                                );
        std::ranges::sort(result, {}, &NativeLevelEntry::path);
        return result;
        }

    fs::path NativeProject::startup_level() const
        {
        auto const entries = levels();
        auto const entry   = std::ranges::find_if(
                                                entries,
                                                [&](auto const & level)
                                                    {
                                                    return level . metadata . id == descriptor_ . startup_level;
                                                    }
                                               );
        if (entry == entries . end())
            {
            throw std::runtime_error("The startup level could not be found in the project.");
            }
        return entry -> path;
        }

    RenderSettings NativeProject::level_render_defaults() const
        {
        return resolve_render_settings(descriptor_ . render_settings) . values;
        }

    assets::NativeDocumentWrite NativeProject::settings_write(ProjectRenderSettings const & settings) const
        {
        auto json = Json::parse(descriptor_contents_);
        write_render_settings(json, settings);
        return {.path = path_, .expected_contents = descriptor_contents_, .contents = json . dump(2) + '\n'};
        }

    void NativeProject::accept_settings_write(ProjectRenderSettings settings, std::string contents)
        {
        descriptor_ . render_settings = std::move(settings);
        descriptor_contents_          = std::move(contents);
        }

    NativeLevelSnapshot NativeProject::read_level(fs::path const & source) const
        {
        auto        path = checked_level_path(source, levels_directory());
        std::string text;
        assets_ . with_read_lock([&] { text = read_document(path); });
        auto level = decode_native_level(text);
        inherit_level_render_settings(level . document, descriptor_ . render_settings);
        static_cast <void>(validate_scene_metadata(level . document));
        return {.level = std::move(level), .path = std::move(path), .contents = std::move(text)};
        }

    assets::NativeDocumentWrite NativeProject::level_write(
            fs::path const &            path,
            NativeLevel const &         level,
            NativeLevelSnapshot const * expected
            ) const
        {
        auto destination = checked_level_path(path, levels_directory());
        if (expected != nullptr && (expected -> path != destination || level . id != expected -> level . id ||
                         level . revision <= expected -> level . revision))
            {
            throw std::invalid_argument("A level update must keep its identity and advance its revision at the open path.");
            }
        return {
                .path = std::move(destination),
                .expected_contents = expected != nullptr ? std::optional(expected -> contents) : std::nullopt,
                .contents = encode_native_level(level)
                };
        }

    void NativeProject::check_level_references(assets::AssetId const asset, fs::path const & ignored_level) const
        {
        for (auto const & entry : levels())
            {
            if (entry . path != ignored_level && std::ranges::contains(entry . metadata . dependencies, asset))
                {
                throw std::runtime_error("An authored level refers to this asset: " + entry . path . string());
                }
            }
        }

    static void create_project(
            fs::path const &              destination,
            std::string                   name,
            NativeLevel                   level,
            assets::AssetDatabase const & database,
            ProjectContentLayout          layout
            )
        {
        normalize_layout(layout);
        level . id       = assets::new_asset_id();
        level . revision = 1U;
        std::vector <assets::NativeAssetWrite> writes;
        for (auto const & asset : database . records())
            {
            writes . push_back({.record = asset, .expected_revision = std::nullopt, .path = {}});
            }
        auto const level_path = layout . levels_root / L"Main.tlevel";
        publish_new_project(
                            destination,
                            {
                            .id = assets::new_asset_id(),
                            .name = std::move(name),
                            .startup_level = level . id,
                            .render_settings = {},
                            .layout = std::move(layout)
                            },
                            writes,
                            {{.path = level_path, .expected_contents = std::nullopt, .contents = encode_native_level(level)}}
                           );
        }

    void create_native_project(fs::path const & destination, std::string name, ProjectContentLayout layout)
        {
        create_project(destination, std::move(name), {.name = "Main", .document = create_default_level()}, {}, std::move(layout));
        }

    void create_native_project(
            fs::path const &              destination,
            std::string                   name,
            NativeLevel                   level,
            assets::AssetDatabase const & database
            )
        {
        create_project(destination, std::move(name), std::move(level), database, {});
        }

    namespace
        {
        OpenedLevel open_source_model(fs::path const & source)
            {
            using namespace DirectX;
            OpenedLevel  opened{.document = create_default_level(), .assets = {}};
            auto const   blueprint   = assets::import_gltf_composition(opened . assets, source, assets::load_gltf(source));
            auto const & composition = *opened . assets . find(blueprint) -> get <assets::CompositionAsset>();
            static_cast <void>(instantiate_composition(opened . document, composition, opened . assets));
            auto const world = evaluate_world(opened . document, opened . assets);
            if (world . sections . empty())
                {
                throw std::runtime_error("The selected glTF has no mesh placements.");
                }
            auto const minimum = XMLoadFloat3(&world . bounds . min);
            auto const maximum = XMLoadFloat3(&world . bounds . max);
            auto const center  = minimum * 0.5F + maximum * 0.5F;
            XMFLOAT3   half_extent{};
            XMStoreFloat3(&half_extent, maximum * 0.5F - minimum * 0.5F);
            double const radius = std::hypot(
                                             static_cast <double>(half_extent . x),
                                             static_cast <double>(half_extent . y),
                                             static_cast <double>(half_extent . z)
                                            );
            double const distance = radius > 0.0 ? radius * 2.65 : 0.25;
            double const far      = distance + radius * 2.0;
            if (!std::isfinite(far) || far > std::numeric_limits <float>::max())
                {
                throw std::runtime_error("The glTF is too large to frame.");
                }
            auto const camera_offset = XMVector3Normalize(XMVectorSet(-0.28F, 0.18F, -1.0F, 0.0F));
            auto &     camera        = *authored_camera(opened . document);
            XMFLOAT3   position{};
            XMStoreFloat3(&position, center + camera_offset * static_cast <float>(distance));
            set_world_position(opened . document, opened . document . active_camera, position);
            if (distance < 0.25 || far > Camera::far_clip)
                {
                camera . near_distance_m = static_cast <float>(
                    std::max(static_cast <double>(std::numeric_limits <float>::min()), distance * 0.001));
                camera . far_distance_m = static_cast <float>(far);
                validate_camera_clip(camera);
                }
            XMFLOAT3 direction{};
            XMStoreFloat3(&direction, -camera_offset);
            camera . turn(std::atan2(direction . x, direction . z), std::asin(std::clamp(direction . y, -1.0F, 1.0F)));
            return opened;
            }
        } // namespace

    OpenedLevel open_level(fs::path const & source)
        {
        if (is_gltf(source))
            {
            return open_source_model(source);
            }
        if (!is_native_project(source) && !is_native_level(source))
            {
            throw std::invalid_argument("Open a .tproject or .tlevel document, or preview a glTF source model.");
            }
        auto const descriptor = is_native_project(source) ? std::optional(source) : find_native_project(source);
        if (!descriptor . has_value())
            {
            auto document = decode_native_level(read_document(source)) . document;
            if (!scene_asset_references(document) . empty())
                {
                throw std::runtime_error("This level needs its owning .tproject.");
                }
            return {.document = std::move(document), .assets = {}};
            }
        NativeProject project(*descriptor);
        OpenedLevel   opened;
        project . asset_store() . with_read_lock(
                                                 [&]
                                                     {
                                                     project . asset_store() . rebuild();
                                                     opened . document = project . read_level(
                                                          is_native_project(source) ? project . startup_level() : source
                                                         ) . level . document;
                                                     auto const references = scene_asset_references(opened . document);
                                                     opened . assets       = assets::AssetDatabase::from_records(
                                                          project . asset_store() . load_closure(references)
                                                         );
                                                     }
                                                );
        return opened;
        }
    } // namespace tajs::scene
