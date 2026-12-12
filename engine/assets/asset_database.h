#pragma once

#include "engine/core/asset_id.h"
#include "engine/entity_graph/entity_graph.h"
#include "engine/entity_graph/scene_document.h"
#include "engine/assets/mesh_asset.h"
#include "engine/assets/surface_material.h"
#include "engine/assets/material_property_types.h"
#include "engine/assets/animation_asset.h"
#include "engine/assets/terrain.h"
#include "engine/assets/procedural_sky.h"
#include "engine/assets/image_based_environment.h"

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

namespace tajs::assets {
enum class AssetKind { StaticMesh, Material, MaterialInstance, Texture2D, EnvironmentTexture, Composition, AnimationSet, Terrain };

constexpr bool has_mesh_geometry(AssetKind kind) { return kind == AssetKind::StaticMesh || kind == AssetKind::Terrain; }

std::string_view asset_kind_name(AssetKind kind);

struct MaterialSlot {
    std::string name;
    AssetId     material;
    std::string id;
    std::string source_key;

    [[nodiscard]] std::string const& identifier() const { return id.empty() ? name : id; }
};

struct StaticMeshPrimitive {
    std::shared_ptr<MeshAsset const> mesh;
    unsigned                         slot = 0;
    bool                             authored_outward_normals = false;
    bool                             cylindrical_bounds = false;
    // Derived terrain products. The ordinary mesh above is always level zero,
    // including collision and authoring/picking consumers.
    std::shared_ptr<TerrainChunkGeometry const> terrain_lods{};
};

enum class SharedCollision { None, Bounds, MeshTriangles };

struct MaterialVariant {
    std::string                              name, key;
    std::vector<scene::MaterialSlotOverride> materials;
};

struct PaintedMeshSurface {
    AssetId                           material;
    unsigned                          columns = 0, rows = 0;
    std::vector<std::uint8_t>         weights{};
    std::shared_ptr<ImageAsset const> mask{};
    bool                              slope_enabled = false;
    float                             slope_low_degrees = 30.F, slope_high_degrees = 60.F;
    std::vector<std::uint8_t>         override_weights{};
};

std::vector<std::uint8_t> terrain_paint_effective_weights(PaintedMeshSurface const& paint, TerrainSource const* terrain);
void rebuild_painted_mesh_mask(PaintedMeshSurface& paint, TerrainSource const* terrain = nullptr);

struct PaintedMeshModifiers {
    unsigned                          columns = 0, rows = 0;
    std::vector<std::uint8_t>         rgba{};
    std::shared_ptr<ImageAsset const> image{};
};
void rebuild_painted_mesh_modifiers(PaintedMeshModifiers& modifiers);

struct StaticMeshAsset {
    std::vector<StaticMeshPrimitive> primitives;
    std::vector<MaterialSlot>        slots;
    SharedCollision                  collision = SharedCollision::None;
    bool                             weld_vertices = false;
    float                            collision_padding_m = 0;
    // Authoring source for a generated mesh. Placements keep the ordinary
    // Static Mesh component and share its material and collision contract.
    std::optional<TerrainSource>        terrain{};
    std::vector<MaterialVariant>        variants{};
    std::optional<PaintedMeshSurface>   paint{};
    std::vector<PaintedMeshSurface>     paint_layers{};
    std::optional<PaintedMeshModifiers> paint_modifiers{};
};

struct SharedCollisionGeometry {
    DirectX::XMFLOAT3                minimum, maximum;
    std::vector<StaticMeshPrimitive> triangles;
};

std::optional<SharedCollisionGeometry> shared_collision_geometry(StaticMeshAsset const& asset);

struct AssetTextureBinding {
    AssetId          texture;
    unsigned         texcoord = 0;
    TextureAddress   address_u = TextureAddress::Repeat;
    TextureAddress   address_v = TextureAddress::Repeat;
    TextureTransform transform{};
    TextureSampling  sampling{};

    bool operator==(AssetTextureBinding const&) const = default;
};

enum class ShadingModel { PhysicallyBased };

struct MaterialAsset {
    SurfaceMaterial surface;
    // Matches the existing material schema starting at BaseColorTexture.
    std::array<AssetTextureBinding, material_texture_count> textures;
    ShadingModel                                            shading_model = ShadingModel::PhysicallyBased;
};

struct MaterialInstanceAsset {
    AssetId                              parent;
    MaterialAsset                        overrides{};
    std::bitset<material_property_count> overridden{};
};

struct TextureExtent {
    unsigned width = 0, height = 0;
    bool operator==(TextureExtent const&) const = default;
};

struct Texture2DAsset {
    std::shared_ptr<ImageAsset const> image;
    TextureColorSpace                 color_space = TextureColorSpace::Automatic;
    TextureCompression                compression = TextureCompression::None;
    bool                              generate_mips = true;
    TextureExtent                     extent{};
};

struct EnvironmentTextureAsset {
    std::vector<std::uint8_t> encoded;
    // Encoded stores the default-sun preview. A Level evaluates this recipe
    // against its active directional sun and caches the resulting HDR image.
    std::optional<ProceduralSkyParameters>       sky{};
    std::shared_ptr<ImageBasedEnvironment const> image_based{};
};

struct CompositionAsset {
    scene::SceneDocument graph;
};

using AssetPayload = std::variant<StaticMeshAsset, MaterialAsset, MaterialInstanceAsset, Texture2DAsset, EnvironmentTextureAsset,
                                  CompositionAsset, AnimationSetAsset>;

enum class ImportSourceMode { Standalone, Managed };

struct ImportProvenance {
    AssetId               group;
    std::string           importer;
    std::uint32_t         importer_version = 1;
    std::string           fingerprint;
    std::string           imported_graph{};
    std::filesystem::path original_source;
    ImportSourceMode      mode = ImportSourceMode::Standalone;
    bool                  allow_index_matches = false;
    bool                  allow_missing_textures = false;

    bool operator==(ImportProvenance const&) const = default;
};

class DeferredAssetPayload {
public:
    using Loader = std::function<std::shared_ptr<AssetPayload const>()>;

    DeferredAssetPayload(AssetKind kind, std::vector<AssetId> dependencies, Loader loader,
                         std::optional<TextureCompression> texture_compression = {});
    std::shared_ptr<AssetPayload const> const& data() const;

    AssetKind const                         kind;
    std::vector<AssetId> const              dependencies;
    std::optional<TextureCompression> const texture_compression;

private:
    mutable std::once_flag                      load_once_;
    mutable Loader                              loader_;
    mutable std::shared_ptr<AssetPayload const> data_;
    mutable std::exception_ptr                  load_error_;
};

struct AssetRecord {
    AssetId                                     id;
    std::string                                 name;
    std::filesystem::path                       folder;
    std::filesystem::path                       source;
    std::string                                 source_key;
    std::uint64_t                               revision = 1;
    std::shared_ptr<AssetPayload const>         payload;
    std::shared_ptr<DeferredAssetPayload const> deferred_payload{};
    std::optional<ImportProvenance>             import_provenance;
    bool                                        scene_document = false;

    [[nodiscard]] bool is_deferred() const { return !payload && deferred_payload; }
    [[nodiscard]] bool has_payload() const { return payload || deferred_payload; }
    [[nodiscard]] AssetKind kind() const;
    [[nodiscard]] TextureCompression texture_compression() const;
    [[nodiscard]] std::vector<AssetId> dependencies() const;
    [[nodiscard]] std::shared_ptr<AssetPayload const> const& payload_data() const;
    [[nodiscard]] bool shares_payload(AssetRecord const& other) const;

    template <class T> [[nodiscard]] T const* get() const {
        if (is_deferred() && deferred_payload->kind != kind_of<T>() &&
            !(std::is_same_v<T, StaticMeshAsset> && deferred_payload->kind == AssetKind::Terrain)) {
            return nullptr;
        }
        return std::get_if<T>(payload_data().get());
    }

private:
    template <class T, std::size_t Index = 0> static consteval AssetKind kind_of() {
        if constexpr (std::is_same_v<T, std::variant_alternative_t<Index, AssetPayload>>) {
            return static_cast<AssetKind>(Index);
        } else {
            return kind_of<T, Index + 1>();
        }
    }
};

class AssetDatabase {
public:
    // Copies share immutable payloads and can stage a batch before publication.
    [[nodiscard]] std::span<AssetRecord const> records() const { return records_; }
    [[nodiscard]] AssetRecord const* find(AssetId id) const;
    [[nodiscard]] AssetRecord const* find(std::filesystem::path const& source, std::string_view source_key) const;
    AssetId create(std::string name, AssetPayload payload, std::filesystem::path folder = {}, std::filesystem::path const& source = {},
                   std::string source_key = {}, std::optional<ImportProvenance> import_provenance = {});
    // Creates an explicit persistent identity; an occupied or empty ID is rejected without changing the catalog.
    AssetId create_with_id(AssetId id, std::string name, AssetPayload payload, std::filesystem::path folder = {},
                           std::filesystem::path const& source = {}, std::string source_key = {},
                           std::optional<ImportProvenance> import_provenance = {});
    void replace(AssetId id, AssetPayload payload);
    void set_import_source(AssetId id, std::filesystem::path const& source, ImportProvenance provenance);
    void rename(AssetId id, std::string name);
    void move(AssetId id, std::filesystem::path folder);
    AssetId duplicate(AssetId id, std::string name);
    void erase(AssetId id);
    [[nodiscard]] std::vector<AssetId> references_to(AssetId id) const;

    // Missing values reset the instance override, or restore the engine default on a material.
    bool set_material_parameter(AssetId id, std::string_view property_name, std::optional<std::string_view> const& value);
    void set_material_texture(AssetId id, std::string_view property_name, std::optional<AssetTextureBinding> const& binding);
    [[nodiscard]] TextureBinding resolve_texture_binding(AssetTextureBinding const& binding) const;
    [[nodiscard]] SurfaceMaterial resolve_material(AssetId id) const;
    void validate_authored_material_geometry(MeshAsset const& mesh, MaterialAsset const& material) const;
    [[nodiscard]] MaterialAsset resolve_authored_material(AssetId id) const;
    void validate() const;
    static AssetDatabase from_records(std::span<AssetRecord const> records);

private:
    [[nodiscard]] AssetRecord const& require(AssetId id) const;
    void check_edit(AssetRecord const& record) const;
    void insert(AssetRecord record);

    std::vector<AssetRecord>                              records_;
    std::unordered_map<AssetId, std::size_t, AssetIdHash> indices_;
    // Import keys and display names are scoped by source/folder. Index the
    // string first, then compare only its candidates instead of the full catalog.
    std::unordered_multimap<std::string, AssetId> source_keys_;
    std::unordered_multimap<std::string, AssetId> names_;
};

void write_static_mesh_bulk(std::ostream& output, StaticMeshAsset const& asset);
std::vector<std::shared_ptr<MeshAsset const>> read_static_mesh_bulk(std::istream& input, std::uint64_t size, unsigned version = 3U,
                                                                    bool allow_terrain_cutouts = false);
} // namespace tajs::assets
