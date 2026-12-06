#include "engine/assets/asset_database.h"

#include "engine/scene/authoring.h"
#include "engine/scene/material_edit.h"

#include <objbase.h>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <concepts>
#include <istream>
#include <ostream>
#include <format>
#include <limits>
#include <ranges>
#include <stdexcept>
#include <type_traits>
#include <unordered_set>
#include <utility>

namespace tajs::assets
    {
    namespace
        {
        using scene::MaterialProperty;
        constexpr auto first_texture = static_cast <std::size_t>(MaterialProperty::BaseColorTexture);

        AssetId generate_asset_id()
            {
            GUID guid{};
            if (FAILED(CoCreateGuid(&guid)))
                {
                throw std::runtime_error("Could not create an asset ID.");
                }
            AssetId id{.high = (static_cast <std::uint64_t>(guid . Data1) << 32U) |
                       (static_cast <std::uint64_t>(guid . Data2) << 16U) | guid . Data3, .low = 0U};
            for (auto const byte : guid . Data4)
                {
                id . low = (id . low << 8) | byte;
                }
            return id;
            }

        std::filesystem::path normalized_folder(std::filesystem::path folder)
            {
            folder = folder . lexically_normal();
            if (folder == ".")
                {
                return {};
                }
            if (!folder . empty() && !folder . has_filename())
                {
                folder = folder . parent_path();
                }
            if (folder . has_root_path() || std::ranges::find(folder, std::filesystem::path("..")) != folder . end())
                {
                throw std::invalid_argument("Asset folders must stay inside the project library.");
                }
            return folder;
            }

        std::filesystem::path normalized_source(std::filesystem::path const & source)
            {
            return source . empty() ? source : std::filesystem::weakly_canonical(std::filesystem::absolute(source));
            }

        bool matches_source(std::filesystem::path const & left, std::filesystem::path const & right)
            {
            if (left == right)
                {
                return true;
                }
            if (left . empty() || right . empty())
                {
                return false;
                }
            std::error_code error;
            return std::filesystem::equivalent(left, right, error);
            }

        MaterialProperty find_property(std::string_view key)
            {
            if (constexpr std::string_view prefix = "material."; key . starts_with(prefix))
                {
                key . remove_prefix(prefix . size());
                }
            auto const metadata = std::ranges::find(scene::material_properties, key, &scene::MaterialPropertyMetadata::name);
            if (metadata == scene::material_properties . end())
                {
                throw std::invalid_argument("Unknown material property.");
                }
            return static_cast <MaterialProperty>(metadata - scene::material_properties . begin());
            }

        bool is_material(AssetKind const kind)
            {
            return kind == AssetKind::Material || kind == AssetKind::MaterialInstance;
            }

        void check_text(std::string_view const text, char const * message)
            {
            if (text . find_first_not_of(" \t") == std::string_view::npos || text . find_first_of("\r\n") != std::string_view::npos ||
                text . find('\0') != std::string_view::npos)
                {
                throw std::invalid_argument(message);
                }
            }

        template <class V> bool finite_vector(V const & value)
            {
            if (!std::isfinite(value . x) || !std::isfinite(value . y))
                {
                return false;
                }
            if constexpr (requires { value . z; })
                {
                if (!std::isfinite(value . z))
                    {
                    return false;
                    }
                }
            if constexpr (requires { value . w; })
                {
                if (!std::isfinite(value . w))
                    {
                    return false;
                    }
                }
            return true;
            }

        void check_mesh(MeshAsset const & mesh)
            {
            if (mesh . vertices . empty() || mesh . indices . empty() || mesh . indices . size() % 3U != 0U ||
                mesh . texcoord_mask > 3 || mesh . tangent_texcoord > 1U ||
                !finite_vector(mesh . min) || !finite_vector(mesh . max) || mesh . min . x > mesh . max . x ||
                mesh . min . y > mesh . max . y || mesh . min . z > mesh . max . z ||
                std::ranges::any_of(mesh . indices, [&](auto const index) { return index >= mesh . vertices . size(); }) ||
                std::ranges::any_of(
                                    mesh . vertices,
                                    [](MeshVertex const & vertex)
                                        {
                                        return !finite_vector(vertex . position) || !finite_vector(vertex . normal) || !
                                               finite_vector(vertex . uv) ||
                                               !finite_vector(vertex . tangent) || !finite_vector(vertex . uv1);
                                        }
                                   ))
                {
                throw std::invalid_argument("The mesh primitive contains invalid geometry, bounds, or UV channels.");
                }
            }

        using MaterialMask                = std::bitset <scene::material_property_count>;
        constexpr MaterialMask all_parameters = ~MaterialMask{};

        void check_material(MaterialAsset const & material, MaterialMask const & active)
            {
            SurfaceMaterial validated;
            for (std::size_t i = 0U; i < scene::material_property_count; ++i)
                {
                auto const property = static_cast <MaterialProperty>(i);
                if (i >= first_texture)
                    {
                    if (scene::material_texture(material . surface, property) . image)
                        {
                        throw std::invalid_argument("Native materials must reference texture assets instead of embedding images.");
                        }
                    if (auto const & binding = material . textures[i - first_texture];
                        active . test(i) && (binding . texcoord > 1U || binding . address_u > TextureAddress::Mirror ||
                                             binding . address_v > TextureAddress::Mirror))
                        {
                        throw std::invalid_argument("The material has an invalid texture binding.");
                        }
                    }
                else if (active . test(i))
                    {
                    scene::material_detail::set_value(validated, property, scene::material_property_value(material . surface, property));
                    }
                }
            }

        void check_payload(AssetPayload const & payload)
            {
            std::visit(
                       []<class T>(T const & asset)
                           {
                           if constexpr (std::is_same_v <T, StaticMeshAsset>)
                               {
                               if (asset . primitives . empty() || asset . slots . empty() || asset . collision >
                                   SharedCollision::MeshTriangles ||
                                   !std::isfinite(asset . collision_padding_m) || asset . collision_padding_m < 0.0F || asset .
                                   collision_padding_m > 10'000.0F)
                                   {
                                   throw std::invalid_argument("A static mesh must have primitives and material slots.");
                                   }
                               std::unordered_set <std::string_view> names;
                               std::unordered_set <std::string_view> identities;
                               for (auto const & slot : asset . slots)
                                   {
                                   check_text(slot . name, "A material slot requires a name.");
                                   check_text(slot . identifier(), "A material slot requires a valid identity.");
                                   if (!names . insert(slot . name) . second)
                                       {
                                       throw std::invalid_argument("Material slot names must be distinct.");
                                       }
                                   if (!identities . insert(slot . identifier()) . second)
                                       {
                                       throw std::invalid_argument("Material slot identities must be distinct.");
                                       }
                                   }
                               for (auto const & primitive : asset . primitives)
                                   {
                                   if (!primitive . mesh || primitive . slot >= asset . slots . size())
                                       {
                                       throw std::invalid_argument("A static mesh primitive references an invalid material slot.");
                                       }
                                   check_mesh(*primitive . mesh);
                                   }
                               }
                           else if constexpr (std::is_same_v <T, MaterialAsset>)
                               {
                               if (asset . shading_model != ShadingModel::PhysicallyBased)
                                   {
                                   throw std::invalid_argument("Unknown shading model.");
                                   }
                               check_material(asset, all_parameters);
                               }
                           else if constexpr (std::is_same_v <T, MaterialInstanceAsset>)
                               {
                               if (!asset . parent)
                                   {
                                   throw std::invalid_argument("A material instance needs a parent material.");
                                   }
                               check_material(asset . overrides, asset . overridden);
                               }
                           else if constexpr (std::is_same_v <T, Texture2DAsset>)
                               {
                               if (!asset . image || asset . image -> encoded . empty() || asset . color_space > TextureColorSpace::Linear
                                   ||
                                   asset . compression > TextureCompression::BC7 || (asset . extent . width == 0U) != (
                                       asset . extent . height == 0U) ||
                                   asset . extent . width > 16'384U || asset . extent . height > 16'384U)
                                   {
                                   throw std::invalid_argument("A texture needs an image and valid import options.");
                                   }
                               if (asset . compression == TextureCompression::BC5 && asset . color_space == TextureColorSpace::SRgb)
                                   {
                                   throw std::invalid_argument("BC5 requires linear or automatic color space.");
                                   }
                               }
                           else if constexpr (std::is_same_v <T, EnvironmentTextureAsset>)
                               {
                               if (asset . encoded . empty())
                                   {
                                   throw std::invalid_argument("An environment texture needs HDR image data.");
                                   }
                               }
                           else if constexpr (std::is_same_v <T, CompositionAsset>)
                               {
                               if (asset . graph . empty())
                                   {
                                   throw std::invalid_argument("A composition must contain a scene payload.");
                                   }
                               }
                           },
                       payload
                      );
            }

        bool normal_texture_slot(std::size_t const index)
            {
            auto const property = static_cast <MaterialProperty>(first_texture + index);
            return property == MaterialProperty::NormalTexture || property == MaterialProperty::CoatNormalTexture;
            }

        void check_dependency_ids(AssetDatabase const & db, AssetRecord const & record)
            {
            for (auto const id : record . dependencies())
                {
                if (db . find(id) == nullptr)
                    {
                    throw std::invalid_argument(std::format("Missing asset dependency {}.", asset_id_string(id)));
                    }
                }
            }

        void check_dependencies(AssetDatabase const & db, AssetRecord const & record)
            {
            auto const require_input = [&](AssetId const id) -> AssetKind
                {
                auto const * target = db . find(id);
                if (target == nullptr)
                    {
                    throw std::invalid_argument(std::format("Missing asset dependency {}.", asset_id_string(id)));
                    }
                return target -> kind();
                };
            check_dependency_ids(db, record);
            if (auto const * mesh = record . get <StaticMeshAsset>())
                {
                for (auto const & slot : mesh -> slots)
                    {
                    if (slot . material && !is_material(require_input(slot . material)))
                        {
                        throw std::invalid_argument("A mesh slot must reference a material or material instance.");
                        }
                    }
                }
            auto const check_textures = [&](MaterialAsset const & material, MaterialMask const & active)
                {
                for (std::size_t i = 0U; i < material . textures . size(); ++i)
                    {
                    auto const target = material . textures[i] . texture;
                    if (!active . test(first_texture + i) || !target)
                        {
                        continue;
                        }
                    auto const * texture = db . find(target) -> get <Texture2DAsset>();
                    if (texture == nullptr)
                        {
                        throw std::invalid_argument("A material binding must reference a 2D texture.");
                        }
                    if (texture -> compression == TextureCompression::BC5 && !normal_texture_slot(i))
                        {
                        throw std::invalid_argument("BC5 assets can only be assigned to normal-map bindings.");
                        }
                    }
                };
            if (auto const * material = record . get <MaterialAsset>())
                {
                check_textures(*material, all_parameters);
                }
            if (auto const * instance = record . get <MaterialInstanceAsset>())
                {
                if (!is_material(require_input(instance -> parent)))
                    {
                    throw std::invalid_argument("A material instance parent must be a material or material instance.");
                    }
                check_textures(instance -> overrides, instance -> overridden);
                }
            if (auto const * texture = record . get <Texture2DAsset>(); texture != nullptr && texture -> compression == TextureCompression::BC5)
                {
                auto const check_usage = [&](MaterialAsset const & material, MaterialMask const & active)
                    {
                    for (std::size_t i = 0U; i < material . textures . size(); ++i)
                        {
                        if (active . test(first_texture + i) && material . textures[i] . texture == record . id && !normal_texture_slot(i))
                            {
                            throw std::invalid_argument("A material uses this texture in a slot that needs more than BC5's two channels.");
                            }
                        }
                    };
                for (auto const & other : db . records())
                    {
                    if (!std::ranges::binary_search(other . dependencies(), record . id))
                        {
                        continue;
                        }
                    if (auto const * material = other . get <MaterialAsset>())
                        {
                        check_usage(*material, all_parameters);
                        }
                    if (auto const * instance = other . get <MaterialInstanceAsset>())
                        {
                        check_usage(instance -> overrides, instance -> overridden);
                        }
                    }
                }
            }

        bool dependency_reaches(AssetDatabase const & db, AssetRecord const & record, AssetId const target)
            {
            auto                                      frontier = record . dependencies();
            std::unordered_set <AssetId, AssetIdHash> visited;
            while (!frontier . empty())
                {
                auto const id = frontier . back();
                frontier . pop_back();
                if (id == target)
                    {
                    return true;
                    }
                if (auto const * child = db . find(id); child != nullptr && visited . insert(id) . second)
                    {
                    auto const grandchildren = child -> dependencies();
                    static_cast <void>(frontier . insert(frontier . end(), grandchildren . begin(), grandchildren . end()));
                    }
                }
            return false;
            }

        void check_metadata(AssetRecord const & record)
            {
            if (!record . id || !record . has_payload() || record . revision == 0U)
                {
                throw std::runtime_error("Invalid asset record identity.");
                }
            check_text(record . name, "An asset needs a single-line name.");
            if (record . name . find_first_of("/\\") != std::string::npos)
                {
                throw std::invalid_argument("Use Move to put an asset in a different folder.");
                }
            if (record . folder != normalized_folder(record . folder))
                {
                throw std::runtime_error("Invalid asset folder.");
                }
            if (!record . source_key . empty())
                {
                if (record . source . empty())
                    {
                    throw std::invalid_argument("An import key requires an import source.");
                    }
                check_text(record . source_key, "An import key must fit on one line.");
                }
            if (record . import_provenance && (record . source . empty() || record . source_key . empty() ||
                                               !record . import_provenance -> group || record . import_provenance -> importer . empty() ||
                                               record . import_provenance -> importer_version == 0U || record . import_provenance ->
                                               original_source . empty()))
                {
                throw std::invalid_argument("Import provenance requires a source, object key, importer and group.");
                }
            }

        std::uint64_t next_revision(std::uint64_t const current)
            {
            if (current == std::numeric_limits <std::uint64_t>::max())
                {
                throw std::overflow_error("Asset revision exhausted.");
                }
            return current + 1U;
            }
        } // namespace

    std::size_t AssetIdHash::operator()(AssetId const id) const noexcept
        {
        return std::hash <std::uint64_t>{}(id . high) ^ std::rotl(std::hash <std::uint64_t>{}(id . low), 1);
        }

    std::string asset_id_string(AssetId const id)
        {
        return std::format(
                           "{:08x}-{:04x}-{:04x}-{:04x}-{:012x}",
                           id . high >> 32,
                           (id . high >> 16) & 0xffffU,
                           id . high & 0xffffU,
                           id . low >> 48,
                           id . low & 0xffffffffffffULL
                          );
        }

    AssetId parse_asset_id(std::string_view text)
        {
        std::array < char, 32U > digits{};
        if (text . size() == digits . size())
            {
            std::ranges::copy(text, digits . begin());
            }
        else if (text . size() == 36U && text[8U] == '-' && text[13U] == '-' && text[18U] == '-' && text[23U] == '-')
            {
            auto output = digits . begin();
            for (std::size_t i = 0U; i < text . size(); ++i)
                {
                if (i != 8U && i != 13U && i != 18U && i != 23U)
                    {
                    *output++ = text[i];
                    }
                }
            }
        else
            {
            throw std::invalid_argument("Expected a 128-bit asset ID.");
            }
        AssetId    id;
        auto const parse = [](char const * first, char const * last, std::uint64_t & result)
            {
            auto const report = std::from_chars(first, last, result, 16);
            return report . ec == std::errc{} && report . ptr == last;
            };
        if (!parse(digits . data(), digits . data() + 16, id . high) || !parse(digits . data() + 16, digits . data() + 32, id . low))
            {
            throw std::invalid_argument("Expected a hexadecimal asset ID.");
            }
        return id;
        }

    std::optional <SharedCollisionGeometry> shared_collision_geometry(StaticMeshAsset const & asset)
        {
        if (asset . collision == SharedCollision::None || asset . primitives . empty())
            {
            return std::nullopt;
            }
        auto minimum = asset . primitives . front() . mesh -> min;
        auto maximum = asset . primitives . front() . mesh -> max;
        for (auto const & primitive : asset . primitives)
            {
            auto const & mesh = *primitive . mesh;
            minimum = {std::min(minimum . x, mesh . min . x), std::min(minimum . y, mesh . min . y), std::min(minimum . z, mesh . min . z)};
            maximum = {std::max(maximum . x, mesh . max . x), std::max(maximum . y, mesh . max . y), std::max(maximum . z, mesh . max . z)};
            }
        if (asset . collision == SharedCollision::MeshTriangles)
            {
            return SharedCollisionGeometry{.minimum = minimum, .maximum = maximum, .triangles = asset . primitives};
            }
        auto const padding = asset . collision_padding_m;
        return SharedCollisionGeometry{
                .minimum = {minimum . x - padding, minimum . y - padding, minimum . z - padding},
                .maximum = {maximum . x + padding, maximum . y + padding, maximum . z + padding},
                .triangles = {}
                };
        }

    std::string_view asset_kind_name(AssetKind kind)
        {
        constexpr std::array <std::string_view, 6U> names{
                "Static Mesh",
                "Material",
                "Material Instance",
                "Texture 2D",
                "Environment Texture",
                "Composition"
                };
        return names . at(static_cast <std::size_t>(kind));
        }

    DeferredAssetPayload::DeferredAssetPayload(
            AssetKind const                 asset_kind,
            std::vector <AssetId>           asset_dependencies,
            std::optional <CompositionRole> composition_role,
            Loader                          loader
            )
        : kind(asset_kind),
          dependencies(std::move(asset_dependencies)),
          role(composition_role),
          loader_(std::move(loader)) {}

    std::shared_ptr <AssetPayload const> const & DeferredAssetPayload::data() const
        {
        std::call_once(
                       load_once_,
                       [this]
                           {
                           try
                               {
                               auto value = loader_();
                               if (!value || static_cast <AssetKind>(value -> index()) != kind)
                                   {
                                   throw std::runtime_error("Asset payload does not match its indexed type.");
                                   }
                               check_payload(*value);
                               AssetRecord decoded;
                               decoded . payload = value;
                               if (decoded . dependencies() != dependencies || decoded . composition_role() != role)
                                   {
                                   throw std::runtime_error("Asset payload does not match its indexed metadata.");
                                   }
                               data_ = std::move(value);
                               }
                           catch (...)
                               {
                               load_error_ = std::current_exception();
                               }
                           loader_ = {};
                           }
                      );
        if (load_error_)
            {
            std::rethrow_exception(load_error_);
            }
        return data_;
        }

    AssetKind AssetRecord::kind() const
        {
        if (is_deferred())
            {
            return deferred_payload -> kind;
            }
        if (!payload)
            {
            throw std::logic_error("The asset has no payload.");
            }
        return static_cast <AssetKind>(payload -> index());
        }

    std::shared_ptr <AssetPayload const> const & AssetRecord::payload_data() const
        {
        return is_deferred() ? deferred_payload -> data() : payload;
        }

    bool AssetRecord::shares_payload(AssetRecord const & other) const
        {
        return payload || other . payload ? payload == other . payload : deferred_payload == other . deferred_payload;
        }

    std::optional <CompositionRole> AssetRecord::composition_role() const
        {
        if (is_deferred())
            {
            return deferred_payload -> role;
            }
        if (auto const * composition = get <CompositionAsset>())
            {
            return composition -> role;
            }
        return std::nullopt;
        }

    std::vector <AssetId> AssetRecord::dependencies() const
        {
        if (is_deferred())
            {
            return deferred_payload -> dependencies;
            }
        std::vector <AssetId> ids;
        auto const            textures = [&](MaterialAsset const & material, MaterialMask const & active)
            {
            for (std::size_t i = 0U; i < material . textures . size(); ++i)
                {
                if (active . test(first_texture + i))
                    {
                    ids . push_back(material . textures[i] . texture);
                    }
                }
            };
        if (auto const * mesh = get <StaticMeshAsset>())
            {
            for (auto const & slot : mesh -> slots)
                {
                ids . push_back(slot . material);
                }
            }
        else if (auto const * material = get <MaterialAsset>())
            {
            textures(*material, all_parameters);
            }
        else if (auto const * instance = get <MaterialInstanceAsset>())
            {
            ids . push_back(instance -> parent);
            textures(instance -> overrides, instance -> overridden);
            }
        else if (auto const * composition = get <CompositionAsset>())
            {
            ids = composition -> references;
            }
        static_cast <void>(std::erase(ids, AssetId{}));
        std::ranges::sort(ids);
        auto const duplicates = std::ranges::unique(ids);
        static_cast <void>(ids . erase(duplicates . begin(), duplicates . end()));
        return ids;
        }

    AssetRecord const * AssetDatabase::find(AssetId const id) const
        {
        auto const index = indices_ . find(id);
        return index == indices_ . end() ? nullptr : &records_[index -> second];
        }

    AssetRecord const * AssetDatabase::find(std::filesystem::path const & source, std::string_view const source_key) const
        {
        if (source . empty())
            {
            return nullptr;
            }
        auto const path  = normalized_source(source);
        auto const match = std::ranges::find_if(
                                                records_,
                                                [&](AssetRecord const & record)
                                                    {
                                                    return record . source_key == source_key && matches_source(record . source, path);
                                                    }
                                               );
        return match == records_ . end() ? nullptr : &*match;
        }

    AssetRecord const & AssetDatabase::require(AssetId const id) const
        {
        if (auto const * record = find(id))
            {
            return *record;
            }
        throw std::invalid_argument(std::format("No asset has ID {}.", asset_id_string(id)));
        }

    void AssetDatabase::check_edit(AssetRecord const & record) const
        {
        check_metadata(record);
        if (auto const * original = find(record . id); original == nullptr || !original -> shares_payload(record))
            {
            check_payload(*record . payload_data());
            check_dependencies(*this, record);
            if (dependency_reaches(*this, record, record . id))
                {
                throw std::invalid_argument("Asset dependencies cannot contain cycles.");
                }
            }
        if (std::ranges::any_of(
                                records_,
                                [&](AssetRecord const & other)
                                    {
                                    return other . id != record . id && other . name == record . name && other . folder == record . folder;
                                    }
                               ))
            {
            throw std::invalid_argument("An asset with that name already exists in this folder.");
            }
        if (auto const * owner = find(record . source, record . source_key); owner != nullptr && owner -> id != record . id)
            {
            throw std::invalid_argument("That import source is already registered under the same import key.");
            }
        }

    AssetId new_asset_id() { return generate_asset_id(); }

    AssetDatabase AssetDatabase::from_records(std::span <AssetRecord const> records)
        {
        AssetDatabase database;
        for (auto const & record : records)
            {
            database . insert(record);
            }
        database . validate();
        return database;
        }

    void AssetDatabase::insert(AssetRecord record)
        {
        auto const [index, added] = indices_ . emplace(record . id, records_ . size());
        if (!added)
            {
            throw std::runtime_error("Duplicate asset identity.");
            }
        try
            {
            records_ . push_back(std::move(record));
            }
        catch (...)
            {
            static_cast <void>(indices_ . erase(index));
            throw;
            }
        }

    AssetId AssetDatabase::create(
            std::string                      name,
            AssetPayload                     payload,
            std::filesystem::path            folder,
            std::filesystem::path const &    source,
            std::string                      source_key,
            std::optional <ImportProvenance> import_provenance
            )
        {
        auto const  id = generate_asset_id();
        AssetRecord record{
                .id = id,
                .name = std::move(name),
                .folder = normalized_folder(std::move(folder)),
                .source = normalized_source(source),
                .source_key = std::move(source_key),
                .revision = 1U,
                .payload = std::make_shared <AssetPayload>(std::move(payload)),
                .deferred_payload = {},
                .import_provenance = std::move(import_provenance)
                };
        check_edit(record);
        insert(std::move(record));
        return id;
        }

    void AssetDatabase::replace(AssetId const id, AssetPayload payload)
        {
        auto record = require(id);
        if (record . kind() != static_cast <AssetKind>(payload . index()))
            {
            throw std::invalid_argument("An existing asset cannot change type.");
            }
        record . revision = next_revision(record . revision);
        record . payload  = std::make_shared <AssetPayload>(std::move(payload));
        record . deferred_payload . reset();
        check_edit(record);
        records_[indices_ . at(id)] = std::move(record);
        }

    void AssetDatabase::set_import_source(AssetId id, std::filesystem::path const & source, ImportProvenance provenance)
        {
        auto       record = require(id);
        auto const path   = normalized_source(source);
        if (record . source == path && record . import_provenance == provenance)
            {
            return;
            }
        record . source            = path;
        record . import_provenance = std::move(provenance);
        record . revision          = next_revision(record . revision);
        check_edit(record);
        records_[indices_ . at(id)] = std::move(record);
        }

    void AssetDatabase::rename(AssetId const id, std::string name)
        {
        auto record = require(id);
        if (record . name == name)
            {
            return;
            }
        record . name = std::move(name);
        check_edit(record);
        records_[indices_ . at(id)] = std::move(record);
        }

    void AssetDatabase::move(AssetId const id, std::filesystem::path folder)
        {
        auto record = require(id);
        auto target = normalized_folder(std::move(folder));
        if (record . folder == target)
            {
            return;
            }
        record . folder = std::move(target);
        check_edit(record);
        records_[indices_ . at(id)] = std::move(record);
        }

    AssetId AssetDatabase::duplicate(AssetId const id, std::string name)
        {
        auto copy   = require(id);
        copy . id   = generate_asset_id();
        copy . name = std::move(name);
        copy . source . clear();
        copy . source_key . clear();
        copy . import_provenance . reset();
        copy . revision = 1U;
        check_edit(copy);
        auto const duplicate_id = copy . id;
        insert(std::move(copy));
        return duplicate_id;
        }

    std::vector <AssetId> AssetDatabase::references_to(AssetId const id) const
        {
        std::vector <AssetId> results;
        for (auto const & record : records_)
            {
            if (auto const dependencies = record . dependencies(); std::ranges::binary_search(dependencies, id))
                {
                results . push_back(record . id);
                }
            }
        return results;
        }

    void AssetDatabase::erase(AssetId const id)
        {
        static_cast <void>(require(id));
        if (!references_to(id) . empty())
            {
            throw std::invalid_argument("Assets that are still referenced cannot be deleted.");
            }
        static_cast <void>(records_ . erase(records_ . begin() + static_cast <std::ptrdiff_t>(indices_ . at(id))));
        static_cast <void>(indices_ . erase(id));
        for (std::size_t i = 0U; i < records_ . size(); ++i)
            {
            indices_ . at(records_[i] . id) = i;
            }
        }

    bool AssetDatabase::set_material_parameter(
            AssetId const                    id,
            std::string_view const           property_name,
            std::optional <std::string_view> value
            )
        {
        auto const property = find_property(property_name);
        auto const slot     = static_cast <std::size_t>(property);
        if (slot >= first_texture)
            {
            throw std::invalid_argument("Select an asset binding to edit this texture property.");
            }
        auto const & record = require(id);
        if (auto const * material = record . get <MaterialAsset>())
            {
            auto       replacement = *material;
            auto const next        = value ?
                                         scene::parse_material_parameter(property, *value) :
                                         scene::material_property_value(SurfaceMaterial{}, property);
            if (!scene::material_detail::set_value(replacement . surface, property, next))
                {
                return false;
                }
            replace(id, std::move(replacement));
            }
        else if (auto const * instance = record . get <MaterialInstanceAsset>())
            {
            auto replacement = *instance;
            if (value)
                {
                auto const next    = scene::parse_material_parameter(property, *value);
                bool const changed = scene::material_detail::set_value(replacement . overrides . surface, property, next);
                if (!changed && replacement . overridden . test(slot))
                    {
                    return false;
                    }
                static_cast <void>(replacement . overridden . set(slot));
                }
            else
                {
                if (!replacement . overridden . test(slot))
                    {
                    return false;
                    }
                static_cast <void>(replacement . overridden . reset(slot));
                }
            replace(id, std::move(replacement));
            }
        else
            {
            throw std::invalid_argument("This asset has no material parameters.");
            }
        return true;
        }

    void AssetDatabase::set_material_texture(
            AssetId const                       id,
            std::string_view const              property_name,
            std::optional <AssetTextureBinding> binding
            )
        {
        auto const slot = static_cast <std::size_t>(find_property(property_name));
        if (slot < first_texture)
            {
            throw std::invalid_argument("Select a material texture property.");
            }
        auto const & record     = require(id);
        auto const   assignment = binding . value_or(AssetTextureBinding{});
        if (auto const * material = record . get <MaterialAsset>())
            {
            if (material -> textures[slot - first_texture] == assignment)
                {
                return;
                }
            auto replacement                             = *material;
            replacement . textures[slot - first_texture] = assignment;
            replace(id, std::move(replacement));
            }
        else if (auto const * instance = record . get <MaterialInstanceAsset>())
            {
            if (instance -> overridden . test(slot) == binding . has_value() &&
                (!binding || instance -> overrides . textures[slot - first_texture] == assignment))
                {
                return;
                }
            auto replacement = *instance;
            static_cast <void>(replacement . overridden . set(slot, binding . has_value()));
            replacement . overrides . textures[slot - first_texture] = assignment;
            replace(id, std::move(replacement));
            }
        else
            {
            throw std::invalid_argument("This asset has no material textures.");
            }
        }

    MaterialAsset AssetDatabase::resolve_authored_material(AssetId const id) const
        {
        if (!id)
            {
            return {};
            }
        std::vector <MaterialInstanceAsset const *> inheritance;
        auto *                                      record = &require(id);
        while (auto const * instance = record -> get <MaterialInstanceAsset>())
            {
            if (inheritance . size() == records_ . size())
                {
                throw std::runtime_error("Cyclic material inheritance.");
                }
            inheritance . push_back(instance);
            record = &require(instance -> parent);
            }
        auto const * material = record -> get <MaterialAsset>();
        if (material == nullptr)
            {
            throw std::invalid_argument("The asset is not a material.");
            }
        auto effective = *material;
        for (auto const layer : std::views::reverse(inheritance))
            {
            auto const & instance = *layer;
            for (auto const i : std::views::iota(std::size_t{0U}, scene::material_property_count))
                {
                if (!instance . overridden . test(i))
                    {
                    continue;
                    }
                if (i >= first_texture)
                    {
                    effective . textures[i - first_texture] = instance . overrides . textures[i - first_texture];
                    }
                else
                    {
                    auto const property = static_cast <MaterialProperty>(i);
                    scene::material_detail::set_value(
                                                      effective . surface,
                                                      property,
                                                      scene::material_property_value(instance . overrides . surface, property)
                                                     );
                    }
                }
            }
        return effective;
        }

    TextureBinding AssetDatabase::resolve_texture_binding(AssetTextureBinding const & binding) const
        {
        if (!binding . texture)
            {
            return {};
            }
        auto const * texture = require(binding . texture) . get <Texture2DAsset>();
        if (texture == nullptr)
            {
            throw std::invalid_argument("Material texture is not a 2D texture asset.");
            }
        return {
                .image = texture -> image,
                .texcoord = binding . texcoord,
                .address_u = binding . address_u,
                .address_v = binding . address_v,
                .color_space = texture -> color_space,
                .compression = texture -> compression,
                .generate_mips = texture -> generate_mips
                };
        }

    SurfaceMaterial AssetDatabase::resolve_material(AssetId const id) const
        {
        auto material = resolve_authored_material(id);
        for (std::size_t i = 0U; i < material . textures . size(); ++i)
            {
            auto const binding = resolve_texture_binding(material . textures[i]);
            if (binding . compression == TextureCompression::BC5 && !normal_texture_slot(i))
                {
                throw std::invalid_argument("BC5 assets can only be assigned to normal-map bindings.");
                }
            scene::material_detail::set_texture_binding(material . surface, static_cast <MaterialProperty>(first_texture + i), binding);
            }
        return material . surface;
        }

    void AssetDatabase::validate() const
        {
        for (auto const & record : records_)
            {
            check_edit(record);
            if (record . is_deferred())
                {
                check_dependency_ids(*this, record);
                }
            else
                {
                check_payload(*record . payload_data());
                check_dependencies(*this, record);
                }
            if (dependency_reaches(*this, record, record . id))
                {
                throw std::invalid_argument("Asset dependencies cannot contain cycles.");
                }
            }
        }

    namespace
        {
        // The disk schema stores little-endian integers and one IEEE 754 value per
        // float. It never persists C++ layouts, pointers or padding.
        class AssetWriter
            {
            public:
                explicit AssetWriter(std::ostream & stream) : stream_(stream) {}

                void raw(void const * data, std::size_t const size)
                    {
                    if (size != 0U && !stream_ . write(static_cast <char const *>(data), static_cast <std::streamsize>(size)))
                        {
                        throw std::runtime_error("Could not write the static mesh bulk data.");
                        }
                    }

                template <std::unsigned_integral T> void integer(T value)
                    {
                    std::array <std::uint8_t, sizeof(T)> bytes{};
                    auto remaining = static_cast <std::uint64_t>(value);
                    for (auto & byte : bytes)
                        {
                        byte = static_cast <std::uint8_t>(remaining & 0xffU);
                        remaining >>= 8U;
                        }
                    raw(bytes . data(), bytes . size());
                    }

                void count(std::size_t const value)
                    {
                    if (value > std::numeric_limits <std::uint32_t>::max())
                        {
                        throw std::length_error("An asset payload is too large.");
                        }
                    integer(static_cast <std::uint32_t>(value));
                    }

                void boolean(bool const value) { integer(value ? std::uint8_t{1U} : std::uint8_t{0U}); }
                void number(float const value) { integer(std::bit_cast <std::uint32_t>(value)); }

                void text(std::string_view const value)
                    {
                    count(value . size());
                    raw(value . data(), value . size());
                    }

                template <class V> void vector(V const & value)
                    {
                    number(value . x);
                    number(value . y);
                    if constexpr (requires { value . z; })
                        {
                        number(value . z);
                        }
                    if constexpr (requires { value . w; })
                        {
                        number(value . w);
                        }
                    }

            private:
                std::ostream & stream_;
            };

        class AssetReader
            {
            public:
                AssetReader(std::istream & stream, std::uint64_t const size) : stream_(stream),
                                                                         remaining_(size) {}

                void raw(void * data, std::size_t const size)
                    {
                    if (size > remaining_ || (size != 0U && !stream_ . read(static_cast <char *>(data), static_cast <std::streamsize>(size))))
                        {
                        throw std::runtime_error("The static mesh bulk data is truncated.");
                        }
                    remaining_ -= size;
                    }

                template <std::unsigned_integral T> T integer()
                    {
                    std::array <std::uint8_t, sizeof(T)> bytes{};
                    raw(bytes . data(), bytes . size());
                    std::uint64_t value = 0U;
                    for (std::size_t i = 0U; i < bytes . size(); ++i)
                        {
                        value |= static_cast <std::uint64_t>(bytes[i]) << (i * 8U);
                        }
                    return static_cast <T>(value);
                    }

                std::size_t count(std::size_t const minimum_size)
                    {
                    auto const count = integer <std::uint32_t>();
                    if (count > remaining_ / minimum_size)
                        {
                        throw std::runtime_error("An asset count exceeds the available payload.");
                        }
                    return count;
                    }

                bool boolean()
                    {
                    auto const value = integer <std::uint8_t>();
                    if (value > 1U)
                        {
                        throw std::runtime_error("Invalid native asset boolean.");
                        }
                    return value == 1U;
                    }

                float number() { return std::bit_cast <float>(integer <std::uint32_t>()); }

                std::string text()
                    {
                    std::string value(count(1U), '\0');
                    raw(value . data(), value . size());
                    return value;
                    }

                template <class V> V vector()
                    {
                    V result{};
                    result . x = number();
                    result . y = number();
                    if constexpr (requires { result . z; })
                        {
                        result . z = number();
                        }
                    if constexpr (requires { result . w; })
                        {
                        result . w = number();
                        }
                    return result;
                    }

                [[nodiscard]] bool at_end() const { return remaining_ == 0U; }

            private:
                std::istream & stream_;
                std::uint64_t  remaining_;
            };

        void write_mesh_geometry(AssetWriter & out, MeshAsset const & mesh)
            {
            out . text(mesh . source_mesh_name);
            out . count(mesh . source_primitive_index);
            out . boolean(mesh . source_name_unique);
            out . integer(mesh . texcoord_mask);
            out . integer <std::uint8_t>(static_cast <std::uint8_t>(mesh . tangent_texcoord));
            out . vector(mesh . min);
            out . vector(mesh . max);
            out . count(mesh . vertices . size());
            for (auto const & vertex : mesh . vertices)
                {
                out . vector(vertex . position);
                out . vector(vertex . normal);
                out . vector(vertex . uv);
                out . vector(vertex . tangent);
                out . vector(vertex . uv1);
                }
            out . count(mesh . indices . size());
            for (auto const index : mesh . indices)
                {
                out . integer(index);
                }
            }

        std::shared_ptr <MeshAsset const> read_mesh_geometry(AssetReader & in)
            {
            auto mesh                      = std::make_shared <MeshAsset>();
            mesh -> source_mesh_name       = in . text();
            mesh -> source_primitive_index = in . integer <std::uint32_t>();
            mesh -> source_name_unique     = in . boolean();
            mesh -> texcoord_mask          = in . integer <std::uint8_t>();
            mesh -> tangent_texcoord       = in . integer <std::uint8_t>();
            mesh -> min                    = in . vector <DirectX::XMFLOAT3>();
            mesh -> max                    = in . vector <DirectX::XMFLOAT3>();
            mesh -> vertices . resize(in . count(14U * sizeof(float)));
            for (auto & vertex : mesh -> vertices)
                {
                vertex = {
                        .position = in . vector <DirectX::XMFLOAT3>(),
                        .normal = in . vector <DirectX::XMFLOAT3>(),
                        .uv = in . vector <DirectX::XMFLOAT2>(),
                        .tangent = in . vector <DirectX::XMFLOAT4>(),
                        .uv1 = in . vector <DirectX::XMFLOAT2>()
                        };
                }
            mesh -> indices . resize(in . count(4U));
            for (auto & index : mesh -> indices)
                {
                index = in . integer <std::uint32_t>();
                }
            return mesh;
            }
        } // namespace

    void write_static_mesh_bulk(std::ostream & output, StaticMeshAsset const & asset)
        {
        AssetWriter writer(output);
        writer . count(asset . primitives . size());
        for (auto const & primitive : asset . primitives)
            {
            if (!primitive . mesh)
                {
                throw std::invalid_argument("A static mesh primitive is missing geometry.");
                }
            check_mesh(*primitive . mesh);
            write_mesh_geometry(writer, *primitive . mesh);
            }
        }

    std::vector <std::shared_ptr <MeshAsset const>> read_static_mesh_bulk(std::istream & input, std::uint64_t const size)
        {
        AssetReader                                     reader(input, size);
        std::vector <std::shared_ptr <MeshAsset const>> meshes(reader . count(43U));
        for (auto & mesh : meshes)
            {
            mesh = read_mesh_geometry(reader);
            check_mesh(*mesh);
            }
        if (!reader . at_end())
            {
            throw std::runtime_error("Unexpected trailing data in static mesh geometry.");
            }
        return meshes;
        }
    } // namespace tajs::assets
