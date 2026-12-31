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
#include <iterator>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <variant>

namespace tajs::assets {
struct CollisionCache;
std::shared_ptr<CollisionCache> make_collision_cache();
}

namespace tajs::assets {
enum class AssetKind { StaticMesh, Material, MaterialInstance, Texture2D, EnvironmentTexture, Scene, AnimationSet, Terrain };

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

enum class SharedCollision { None, Bounds, MeshTriangles, Sphere, ConvexHull, Compound, SimplifiedMesh };
inline constexpr std::array<std::string_view, 7> shared_collision_names{"none",        "bounds",   "mesh_triangles", "sphere",
                                                                        "convex_hull", "compound", "simplified_mesh"};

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

struct CanonicalMesh;
struct StaticMeshAsset {
    std::vector<StaticMeshPrimitive>     primitives;
    std::vector<MaterialSlot>            slots;
    std::shared_ptr<CanonicalMesh const> canonical{};
    SharedCollision                      collision = SharedCollision::None;
    bool                                 weld_vertices = false;
    float                                collision_padding_m = 0;
    // Authoring source for a generated mesh. Placements keep the ordinary
    // Static Mesh component and share its material and collision contract.
    std::optional<TerrainSource>            terrain{};
    std::vector<MaterialVariant>            variants{};
    std::optional<PaintedMeshSurface>       paint{};
    std::vector<PaintedMeshSurface>         paint_layers{};
    std::optional<PaintedMeshModifiers>     paint_modifiers{};
    std::shared_ptr<assets::CollisionCache> collision_cache = assets::make_collision_cache();
};

struct SharedCollisionGeometry {
    DirectX::XMFLOAT3                minimum, maximum;
    std::vector<StaticMeshPrimitive> triangles;
};

std::optional<SharedCollisionGeometry> shared_collision_geometry(StaticMeshAsset const& asset);

struct MetallicRoughnessExpression {
    MetallicRoughnessChannels channels;
    // Without a secondary source both channels read the primary image.
    AssetId                           metallic_texture;
    std::optional<TextureCompression> compression{};
    // Absent means inherit the primary mapping, including later edits.
    std::optional<TextureMapping> metallic_mapping{};

    [[nodiscard]] bool valid(AssetId primary) const {
        using enum RoughnessChannel;
        return primary && valid_metallic_roughness_channels(channels) && (!metallic_mapping || metallic_texture) &&
               (!metallic_texture ||
                ((metallic_texture != primary || metallic_mapping) && channels.roughness != One && channels.metallic != One)) &&
               (!compression || *compression == TextureCompression::None || *compression == TextureCompression::BC7 ||
                *compression == TextureCompression::BC5MetallicRoughness);
    }

    [[nodiscard]] TextureCompression product_format(TextureCompression source) const {
        // A red-only or tangent-normal source codec describes the source's
        // other consumers. Neither layout can carry cooked G/B fields.
        return compression.value_or(source == TextureCompression::BC4 || source == TextureCompression::BC5 ? TextureCompression::None
                                                                                                           : source);
    }

    bool operator==(MetallicRoughnessExpression const&) const = default;
};

struct AssetTextureBinding {
    AssetId                                    texture;
    unsigned                                   texcoord = 0;
    TextureAddress                             address_u = TextureAddress::Repeat;
    TextureAddress                             address_v = TextureAddress::Repeat;
    TextureTransform                           transform{};
    TextureSampling                            sampling{};
    std::optional<MetallicRoughnessExpression> metallic_roughness{};

    bool operator==(AssetTextureBinding const&) const = default;
};

inline TextureMapping texture_mapping(AssetTextureBinding const& binding) {
    return {binding.texcoord, binding.address_u, binding.address_v, binding.transform, binding.sampling};
}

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

// Derived during resolution, in base-to-leaf order. Explicit overrides
// own their property even when the value equals the inherited one.
struct MaterialSources {
    std::vector<AssetId>                         chain;
    std::array<AssetId, material_property_count> properties{};
};

struct TextureExtent {
    unsigned width = 0, height = 0;
    bool operator==(TextureExtent const&) const = default;
};

enum class TextureGroup { Unused, Color, Normal, Masks, AlphaColor, Occlusion, MetallicRoughness, Mixed, Preserve };
// Opt-in comparison of cooked products against the linear RGBA8 chain.
// The saved measurements explain the resolved format without recooking on
// every inspector refresh. No shader or product depends on the budget.
struct NormalProductError {
    double        worst_degrees = 0;
    std::uint64_t sign_changes = 0;
    bool operator==(NormalProductError const&) const = default;
};
struct NormalSelection {
    double             limit_degrees = 5;
    NormalProductError bc5{}, bc7{};
    std::uint64_t      xyz_bytes = 0, block_bytes = 0;
    bool               negative_source = false;
    [[nodiscard]] TextureCompression choose() const;
    bool operator==(NormalSelection const&) const = default;
};

struct Texture2DAsset {
    std::shared_ptr<ImageAsset const> image;
    TextureColorSpace                 color_space = TextureColorSpace::Automatic;
    TextureCompression                compression = TextureCompression::None;
    bool                              generate_mips = true;
    unsigned                          max_dimension = 0;
    TextureExtent                     extent{};
    TextureGroup                      group = TextureGroup::Unused;
    bool                              compression_override = false;
    std::optional<NormalSelection>    normal_selection{};
};

void include_texture_usage(TextureGroup& group, SurfaceMaterial const& material, std::size_t slot);
void apply_texture_import_policy(Texture2DAsset& texture, TextureGroup group);
std::string_view normal_selection_exclusion(Texture2DAsset const& texture);
void set_normal_error_limit(Texture2DAsset& texture, double degrees);
struct TextureCompressionChoice {
    std::string value, label;
};
std::vector<TextureCompressionChoice> texture_compression_choices(Texture2DAsset const& texture);
std::string_view texture_compression_value(Texture2DAsset const& texture);
std::string_view texture_compression_label(TextureCompression compression);
void set_texture_compression(Texture2DAsset& texture, std::string_view value);

struct EnvironmentTextureAsset {
    std::vector<std::uint8_t> encoded;
    // A procedural recipe is evaluated on the GPU and carries no image bulk.
    std::optional<ProceduralSkyParameters>       sky{};
    std::shared_ptr<ImageBasedEnvironment const> image_based{};
};

struct SceneAsset {
    scene::SceneDocument graph;
};

using AssetPayload = std::variant<StaticMeshAsset, MaterialAsset, MaterialInstanceAsset, Texture2DAsset, EnvironmentTextureAsset,
                                  SceneAsset, AnimationSetAsset>;

enum class ImportSourceMode { TrackOriginal, ProjectSource };

struct SnapshotFile {
    std::filesystem::path path;
    std::string           fingerprint;
    std::uint64_t         size{};
    bool operator==(SnapshotFile const&) const = default;
};

// Only the imported Scene or standalone image owns the closure. A staged
// revision owns immutable scratch bytes, a reopened revision pins its reader.
struct ImportSnapshot {
    using Consumer = std::function<void(std::span<std::uint8_t const>)>;
    std::vector<SnapshotFile>                                 files;
    std::function<void(SnapshotFile const&, Consumer const&)> visit;
    // Stable across renames of the tracked original.
    std::filesystem::path primary;
    bool operator==(ImportSnapshot const& other) const { return primary == other.primary && files == other.files; }
};

struct ImportProvenance {
    AssetId               group;
    std::string           importer;
    std::uint32_t         importer_version = 1;
    std::string           fingerprint;
    std::string           imported_graph{};
    std::filesystem::path original_source;
    ImportSourceMode      mode = ImportSourceMode::TrackOriginal;
    bool                  allow_index_matches = false;
    bool                  allow_missing_textures = false;

    std::string import_state{};
    // Current upstream manifest for relocation and verification. No object ownership.
    std::vector<SnapshotFile> inputs{};
    ImportSnapshot            snapshot{};

    auto const& source_files() const { return inputs.empty() ? snapshot.files : inputs; }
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
    // Ordered and non-contiguous. Iterators refer to the database, not the temporary range.
    struct Records {
        struct Iterator {
            using value_type = AssetRecord;
            using difference_type = std::ptrdiff_t;
            using pointer = AssetRecord const*;
            using reference = AssetRecord const&;
            using iterator_category = std::forward_iterator_tag;
            AssetDatabase const* database = nullptr;
            std::size_t          index = 0;
            reference operator*() const { return database->at(index); }
            pointer operator->() const { return &**this; }
            Iterator& operator++() {
                ++index;
                return *this;
            }
            Iterator operator++(int) {
                auto old = *this;
                ++*this;
                return old;
            }
            bool operator==(Iterator const&) const = default;
        };
        AssetDatabase const* database;
        Iterator begin() const { return {database, 0}; }
        Iterator end() const { return {database, size()}; }
        std::size_t size() const { return database->size_; }
        bool empty() const { return size() == 0; }
        AssetRecord const& operator[](std::size_t index) const { return database->at(index); }
    };
    [[nodiscard]] Records records() const { return {this}; }
    [[nodiscard]] std::vector<AssetId> change_candidates(AssetDatabase const& previous) const;
    // Restore a transaction without rebuilding unrelated records or indices.
    [[nodiscard]] AssetDatabase with_changes(std::span<AssetRecord const> edits, std::span<AssetId const> removed = {}) const;
    void validate_changes(std::span<AssetId const> ids) const;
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
    [[nodiscard]] SurfaceMaterial resolve_material(AssetId id) const;
    void validate_authored_material_geometry(MeshAsset const& mesh, MaterialAsset const& material) const;
    [[nodiscard]] MaterialAsset resolve_authored_material(AssetId id, MaterialSources* sources = nullptr) const;
    void validate() const;
    static AssetDatabase from_records(std::span<AssetRecord const> records);

private:
    [[nodiscard]] AssetRecord const& require(AssetId id) const;
    void check_edit(AssetRecord const& record, bool check_source = true) const;
    void insert(AssetRecord record);
    void remove_records(std::span<AssetId const> ids);

    static constexpr std::size_t page_size = 64;
    using Page = std::vector<AssetRecord>;
    struct Index {
        std::unordered_map<AssetId, std::size_t, AssetIdHash> indices;
        std::unordered_multimap<std::string, AssetId>         source_keys;
        std::unordered_multimap<std::string, AssetId>         names;
    };
    using Incoming = std::unordered_map<AssetId, std::vector<AssetId>, AssetIdHash>;
    std::array<std::shared_ptr<Incoming>, 64> incoming_{};
    std::shared_ptr<Index>                    index_ = std::make_shared<Index>();
    std::vector<std::shared_ptr<Page>>        pages_;
    std::size_t                               size_ = 0;
    [[nodiscard]] AssetRecord const& at(std::size_t i) const { return (*pages_[i / page_size])[i % page_size]; }
    AssetRecord& writable(std::size_t i);
    void detach_index();
    void update_references(AssetId owner, std::span<AssetId const> before, std::span<AssetId const> after);
};

void write_static_mesh_bulk(std::ostream& output, StaticMeshAsset const& asset, bool compressed = false);
std::vector<std::shared_ptr<MeshAsset const>> read_static_mesh_bulk(std::istream& input, std::uint64_t size, unsigned version = 3U,
                                                                    bool allow_terrain_cutouts = false);
} // namespace tajs::assets

template <> inline constexpr bool std::ranges::enable_borrowed_range<tajs::assets::AssetDatabase::Records> = true;
