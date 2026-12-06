#pragma once

#include "engine/assets/asset_id.h"
#include "engine/assets/mesh_asset.h"
#include "engine/assets/surface_material.h"
#include "engine/scene/material_property_types.h"

#include <array>
#include <bitset>
#include <exception>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <variant>

namespace tajs::assets
    {
    enum class AssetKind { StaticMesh, Material, MaterialInstance, Texture2D, EnvironmentTexture, Composition };

    std::string_view asset_kind_name(AssetKind kind);

    struct MaterialSlot
        {
        std::string name;
        AssetId     material;
        std::string id;
        std::string source_key;

        [[nodiscard]] std::string const & identifier() const { return id . empty() ? name : id; }
        };

    struct StaticMeshPrimitive
        {
        std::shared_ptr <MeshAsset const> mesh;
        unsigned                          slot                     = 0;
        bool                              authored_outward_normals = false;
        bool                              cylindrical_bounds       = false;
        };

    enum class SharedCollision { None, Bounds, MeshTriangles };

    struct StaticMeshAsset
        {
        std::vector <StaticMeshPrimitive> primitives;
        std::vector <MaterialSlot>        slots;
        SharedCollision                   collision           = SharedCollision::None;
        bool                              weld_vertices       = false;
        float                             collision_padding_m = 0;
        };

    struct SharedCollisionGeometry
        {
        DirectX::XMFLOAT3                     minimum, maximum;
        std::span <StaticMeshPrimitive const> triangles;
        };

    std::optional <SharedCollisionGeometry> shared_collision_geometry(StaticMeshAsset const & asset);

    struct AssetTextureBinding
        {
        AssetId        texture;
        unsigned       texcoord  = 0;
        TextureAddress address_u = TextureAddress::Repeat;
        TextureAddress address_v = TextureAddress::Repeat;

        bool operator==(AssetTextureBinding const &) const = default;
        };

    enum class ShadingModel { PhysicallyBased };

    struct MaterialAsset
        {
        SurfaceMaterial                                                 surface;
        // Matches the existing material schema starting at BaseColorTexture.
        std::array <AssetTextureBinding, scene::material_texture_count> textures;
        ShadingModel                                                    shading_model = ShadingModel::PhysicallyBased;
        };

    struct MaterialInstanceAsset
        {
        AssetId                                      parent;
        MaterialAsset                                overrides{};
        std::bitset <scene::material_property_count> overridden{};
        };

    struct TextureExtent
        {
        unsigned width = 0, height = 0;
        bool     operator==(TextureExtent const &) const = default;
        };

    struct Texture2DAsset
        {
        std::shared_ptr <ImageAsset const> image;
        TextureColorSpace                  color_space   = TextureColorSpace::Automatic;
        TextureCompression                 compression   = TextureCompression::None;
        bool                               generate_mips = true;
        TextureExtent                      extent{};
        };

    struct EnvironmentTextureAsset
        {
        std::vector <std::uint8_t> encoded;
        };

    enum class CompositionRole { Blueprint, Scene };

    struct CompositionAsset
        {
        std::string           graph;
        std::vector <AssetId> references;
        CompositionRole       role = CompositionRole::Blueprint;
        };

    using AssetPayload = std::variant <StaticMeshAsset, MaterialAsset, MaterialInstanceAsset, Texture2DAsset,
                                       EnvironmentTextureAsset, CompositionAsset>;

    enum class ImportSourceMode { Standalone, Managed };

    struct ImportProvenance
        {
        AssetId               group;
        std::string           importer;
        std::uint32_t         importer_version = 1;
        std::string           fingerprint;
        std::string           imported_graph{};
        std::filesystem::path original_source;
        ImportSourceMode      mode                = ImportSourceMode::Standalone;
        bool                  allow_index_matches = false;

        bool operator==(ImportProvenance const &) const = default;
        };

    class DeferredAssetPayload
        {
        public:
            using Loader = std::function <std::shared_ptr <AssetPayload const>()>;

            DeferredAssetPayload(
                    AssetKind                       kind,
                    std::vector <AssetId>           dependencies,
                    std::optional <CompositionRole> role,
                    Loader                          loader
                    );
            std::shared_ptr <AssetPayload const> const & data() const;

            AssetKind const                       kind;
            std::vector <AssetId> const           dependencies;
            std::optional <CompositionRole> const role;

        private:
            mutable std::once_flag                       load_once_;
            mutable Loader                               loader_;
            mutable std::shared_ptr <AssetPayload const> data_;
            mutable std::exception_ptr                   load_error_;
        };

    struct AssetRecord
        {
        AssetId                                      id;
        std::string                                  name;
        std::filesystem::path                        folder;
        std::filesystem::path                        source;
        std::string                                  source_key;
        std::uint64_t                                revision = 1;
        std::shared_ptr <AssetPayload const>         payload;
        std::shared_ptr <DeferredAssetPayload const> deferred_payload{};
        std::optional <ImportProvenance>             import_provenance;

        [[nodiscard]] bool                                         is_deferred() const { return !payload && deferred_payload; }
        [[nodiscard]] bool                                         has_payload() const { return payload || deferred_payload; }
        [[nodiscard]] AssetKind                                    kind() const;
        [[nodiscard]] std::vector <AssetId>                        dependencies() const;
        [[nodiscard]] std::optional <CompositionRole>              composition_role() const;
        [[nodiscard]] std::shared_ptr <AssetPayload const> const & payload_data() const;
        [[nodiscard]] bool                                         shares_payload(AssetRecord const & other) const;

        template <class T> [[nodiscard]] T const * get() const
            {
            if (is_deferred() && deferred_payload -> kind != kind_of <T>())
                return nullptr;
            return std::get_if <T>(payload_data() . get());
            }

        private:
            template <class T, std::size_t Index = 0> static consteval AssetKind kind_of()
                {
                if constexpr (std::is_same_v <T, std::variant_alternative_t <Index, AssetPayload>>)
                    {
                    return static_cast <AssetKind>(Index);
                    }
                else
                    {
                    return kind_of <T, Index + 1>();
                    }
                }
        };

    class AssetDatabase
        {
        public:
            // Copies share immutable payloads and can stage a batch before publication.
            [[nodiscard]] std::span <AssetRecord const> records() const { return records_; }
            [[nodiscard]] AssetRecord const *           find(AssetId id) const;
            [[nodiscard]] AssetRecord const *           find(std::filesystem::path const & source, std::string_view source_key) const;
            AssetId                       create(
                    std::string                      name,
                    AssetPayload                     payload,
                    std::filesystem::path            folder            = {},
                    std::filesystem::path const &    source            = {},
                    std::string                      source_key        = {},
                    std::optional <ImportProvenance> import_provenance = {}
                    );
            void                  replace(AssetId id, AssetPayload payload);
            void                  set_import_source(AssetId id, std::filesystem::path const & source, ImportProvenance provenance);
            void                  rename(AssetId id, std::string name);
            void                  move(AssetId id, std::filesystem::path folder);
            AssetId               duplicate(AssetId id, std::string name);
            void                  erase(AssetId id);
            [[nodiscard]] std::vector <AssetId> references_to(AssetId id) const;

            // Missing values reset the instance override, or restore the engine default on a material.
            bool                 set_material_parameter(AssetId id, std::string_view property_name, std::optional <std::string_view> const & value);
            void                 set_material_texture(AssetId id, std::string_view property_name, std::optional <AssetTextureBinding> const & binding);
            [[nodiscard]] TextureBinding       resolve_texture_binding(AssetTextureBinding const & binding) const;
            [[nodiscard]] SurfaceMaterial      resolve_material(AssetId id) const;
            [[nodiscard]] MaterialAsset        resolve_authored_material(AssetId id) const;
            void                 validate() const;
            static AssetDatabase from_records(std::span <AssetRecord const> records);

        private:
            [[nodiscard]] AssetRecord const & require(AssetId id) const;
            void                check_edit(AssetRecord const & record) const;
            void                insert(AssetRecord record);

            std::vector <AssetRecord>                              records_;
            std::unordered_map <AssetId, std::size_t, AssetIdHash> indices_;
        };

    void                                            write_static_mesh_bulk(std::ostream & output, StaticMeshAsset const & asset);
    std::vector <std::shared_ptr <MeshAsset const>> read_static_mesh_bulk(std::istream & input, std::uint64_t size);
    } // namespace tajs::assets
