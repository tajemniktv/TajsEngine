#pragma once

#include "engine/assets/asset_id.h"
#include "engine/assets/mesh_asset.h"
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

namespace tajs::assets {

enum class AssetKind { StaticMesh, Material, MaterialInstance, Texture2D, EnvironmentTexture, Prefab, Level };
std::string_view asset_kind_name(AssetKind kind);

struct MaterialSlot {
    std::string name;
    AssetId material;
    std::string id;
    std::string source_key;

    const std::string &identifier() const { return id.empty() ? name : id; }
};

struct StaticMeshPrimitive {
    std::shared_ptr<const MeshAsset> mesh;
    unsigned slot = 0;
    bool authored_outward_normals = false;
    bool cylindrical_bounds = false;
};

enum class SharedCollision { None, Bounds, MeshTriangles };

struct StaticMeshAsset {
    std::vector<StaticMeshPrimitive> primitives;
    std::vector<MaterialSlot> slots;
    SharedCollision collision = SharedCollision::None;
};

struct AssetTextureBinding {
    AssetId texture;
    unsigned texcoord = 0;
    TextureAddress address_u = TextureAddress::Repeat;
    TextureAddress address_v = TextureAddress::Repeat;

    bool operator==(const AssetTextureBinding &) const = default;
};

struct MaterialAsset {
    SurfaceMaterial surface;
    // Matches the existing material schema starting at BaseColorTexture.
    std::array<AssetTextureBinding, scene::material_texture_count> textures;
};

struct MaterialInstanceAsset {
    AssetId parent;
    MaterialAsset overrides;
    std::bitset<scene::material_property_count> overridden;
};

struct Texture2DAsset {
    std::shared_ptr<const ImageAsset> image;
    TextureColorSpace color_space = TextureColorSpace::Automatic;
    TextureCompression compression = TextureCompression::None;
    bool generate_mips = true;
};

struct EnvironmentTextureAsset {
    std::vector<std::uint8_t> encoded;
};

enum class CompositionRole { Blueprint, Scene };

struct PrefabAsset {
    std::string scene;
    std::vector<AssetId> references;
    CompositionRole role = CompositionRole::Blueprint;
};

struct LevelAsset {
    std::filesystem::path scene;
};

using AssetPayload = std::variant<StaticMeshAsset, MaterialAsset, MaterialInstanceAsset, Texture2DAsset,
                                  EnvironmentTextureAsset, PrefabAsset, LevelAsset>;

class DeferredAssetPayload {
public:
    using Loader = std::function<std::shared_ptr<const AssetPayload>()>;

    DeferredAssetPayload(AssetKind kind, std::vector<AssetId> dependencies,
                         std::optional<CompositionRole> role, Loader loader);
    const std::shared_ptr<const AssetPayload> &data() const;

    const AssetKind kind;
    const std::vector<AssetId> dependencies;
    const std::optional<CompositionRole> role;

private:
    mutable std::once_flag load_once_;
    mutable Loader loader_;
    mutable std::shared_ptr<const AssetPayload> data_;
    mutable std::exception_ptr load_error_;
};

struct AssetRecord {
    AssetId id;
    std::string name;
    std::filesystem::path folder;
    std::filesystem::path source;
    std::string source_key;
    std::uint64_t revision = 1;
    std::shared_ptr<const AssetPayload> payload;
    std::shared_ptr<const DeferredAssetPayload> deferred_payload{};

    bool is_deferred() const { return !payload && deferred_payload; }
    bool has_payload() const { return payload || deferred_payload; }
    AssetKind kind() const;
    std::vector<AssetId> dependencies() const;
    std::optional<CompositionRole> composition_role() const;
    const std::shared_ptr<const AssetPayload> &payload_data() const;
    bool shares_payload(const AssetRecord &other) const;

    template<class T> const T *get() const {
        if (is_deferred() && deferred_payload->kind != kind_of<T>()) return nullptr;
        return std::get_if<T>(payload_data().get());
    }

private:
    template<class T, std::size_t Index = 0> static consteval AssetKind kind_of() {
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
    std::span<const AssetRecord> records() const { return records_; }
    const AssetRecord *find(AssetId id) const;
    const AssetRecord *find(const std::filesystem::path &source, std::string_view source_key) const;
    AssetId create(std::string name, AssetPayload payload, std::filesystem::path folder = {},
                   std::filesystem::path source = {}, std::string source_key = {});
    void replace(AssetId id, AssetPayload payload);
    void rename(AssetId id, std::string name);
    void move(AssetId id, std::filesystem::path folder);
    AssetId duplicate(AssetId id, std::string name);
    void erase(AssetId id);
    std::vector<AssetId> references_to(AssetId id) const;

    // Missing values reset the instance override, or restore the engine default on a material.
    bool set_material_parameter(AssetId id, std::string_view property, std::optional<std::string_view> value);
    void set_material_texture(AssetId id, std::string_view property, std::optional<AssetTextureBinding> binding);
    TextureBinding resolve_texture_binding(const AssetTextureBinding &binding) const;
    SurfaceMaterial resolve_material(AssetId id) const;
    MaterialAsset resolve_authored_material(AssetId id) const;
    void validate() const;
    static AssetDatabase from_records(std::span<const AssetRecord> records);

private:
    friend AssetDatabase load_asset_database(const std::filesystem::path &path);

    const AssetRecord &require(AssetId id) const;
    void check_edit(const AssetRecord &record) const;
    void insert(AssetRecord record);

    std::vector<AssetRecord> records_;
    std::unordered_map<AssetId, std::size_t, AssetIdHash> indices_;
};

AssetDatabase load_asset_database(const std::filesystem::path &path);
void save_asset_database(const std::filesystem::path &path, const AssetDatabase &database);
void write_static_mesh_bulk(std::ostream &output, const StaticMeshAsset &asset);
std::vector<std::shared_ptr<const MeshAsset>> read_static_mesh_bulk(std::istream &input, std::uint64_t size);

} // namespace tajs::assets
