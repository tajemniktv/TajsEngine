#pragma once

#include "engine/core/asset_id.h"
#include "engine/entity_graph/sky_parameters.h"
#include "engine/ecs/world.h"

#include <DirectXMath.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace tajs::assets {
struct StaticMeshAsset;
std::vector<AssetId> terrain_data_references(StaticMeshAsset const& terrain);
}

namespace tajs::scene {
using EntityId = std::uint64_t;

// Authored IDs use the lower half; resolved Composition members use the upper half.
inline constexpr EntityId first_inherited_entity_id = EntityId{1} << 63U;

struct SceneEntityKey {
    assets::AssetId composition{};
    EntityId        entity = 0;

    bool operator==(SceneEntityKey const&) const = default;
};

// An empty path denotes a local entity. Otherwise entity is the local placement
// and the path walks source definitions, including nested placements.
struct SceneEntityAddress {
    EntityId                    entity = 0;
    std::vector<SceneEntityKey> path{};

    bool operator==(SceneEntityAddress const&) const = default;
};

struct SceneBinding {
    SceneEntityAddress owner;
    std::string        field; // /parent or a registered component's entity field
    SceneEntityAddress target;

    bool operator==(SceneBinding const&) const = default;
};

struct ScenePropertyOverride {
    // JSON pointer into the native entity record. A missing value removes an optional field.
    std::string                property;
    std::optional<std::string> value{};

    bool operator==(ScenePropertyOverride const&) const = default;
};

struct SceneEntityOverride {
    std::vector<SceneEntityKey>        path{};
    std::vector<ScenePropertyOverride> properties{};

    bool operator==(SceneEntityOverride const&) const = default;
};

struct LinkedSceneInstance {
    assets::AssetId                  source{};
    std::vector<SceneEntityOverride> overrides{};
    bool operator==(LinkedSceneInstance const&) const = default;
};

enum class CameraProjection { Perspective, Orthographic };

struct Camera {
    static constexpr float near_clip = 0.05F;
    static constexpr float far_clip = 250.0F;

    DirectX::XMFLOAT3      position{};
    float                  yaw = 0;
    float                  pitch = 0;
    float                  near_distance_m = near_clip;
    float                  far_distance_m = far_clip;
    static constexpr float default_vertical_fov_degrees = 56.25F;
    float                  vertical_fov_degrees = default_vertical_fov_degrees;
    CameraProjection       projection_kind = CameraProjection::Perspective;
    float                  aspect_ratio = 0; // Zero follows the viewport.
    float                  orthographic_width_m = 2;
    float                  orthographic_height_m = 2;
    float                  roll = 0;
    // Homogeneous medium at the camera origin. Coefficients are inverse metres.
    DirectX::XMFLOAT3 medium_absorption{};
    DirectX::XMFLOAT3 medium_scattering{};
    float             medium_anisotropy = 0;
    // Evaluated camera transforms may reflect their film plane. The proper
    // view rotation retains X/Z; projection restores the authored Y direction.
    bool  reflected_y = false;
    float aperture_f_number = 5.6F;

    [[nodiscard]] DirectX::XMVECTOR forward() const;
    [[nodiscard]] DirectX::XMMATRIX view() const;
    [[nodiscard]] DirectX::XMMATRIX projection(float aspect) const;
    void move(float forward_distance, float right_distance, float up_distance);
    void turn(float yaw_delta, float pitch_delta);
};

struct CameraComponent {
    float             near_distance_m = Camera::near_clip;
    float             far_distance_m = Camera::far_clip;
    float             vertical_fov_degrees = Camera::default_vertical_fov_degrees;
    CameraProjection  projection_kind = CameraProjection::Perspective;
    float             aspect_ratio = 0;
    float             orthographic_width_m = 2;
    float             orthographic_height_m = 2;
    DirectX::XMFLOAT3 medium_absorption{};
    DirectX::XMFLOAT3 medium_scattering{};
    float             medium_anisotropy = 0;
    bool              inherit_clipping = false;
    float             aperture_f_number = 5.6F;

    bool operator==(CameraComponent const& other) const {
        return near_distance_m == other.near_distance_m && far_distance_m == other.far_distance_m &&
               vertical_fov_degrees == other.vertical_fov_degrees && projection_kind == other.projection_kind &&
               aspect_ratio == other.aspect_ratio && orthographic_width_m == other.orthographic_width_m &&
               orthographic_height_m == other.orthographic_height_m && medium_absorption.x == other.medium_absorption.x &&
               medium_absorption.y == other.medium_absorption.y && medium_absorption.z == other.medium_absorption.z &&
               medium_scattering.x == other.medium_scattering.x && medium_scattering.y == other.medium_scattering.y &&
               medium_scattering.z == other.medium_scattering.z && medium_anisotropy == other.medium_anisotropy &&
               inherit_clipping == other.inherit_clipping && aperture_f_number == other.aperture_f_number;
    }
};

struct CameraClipping {
    float near_distance_m = Camera::near_clip;
    float far_distance_m = Camera::far_clip;
};

struct LightProperties {
    DirectX::XMFLOAT3 color{1, 1, 1};
    float             intensity = 120; // Candela.
    float             range = 12;      // Meters; zero has no distance cutoff.
    float             inner_degrees = 18;
    float             outer_degrees = 32;
    bool              shadows = true;
    float             width_m = 1;
    float             height_m = 1;
    bool              ellipse = false;
    bool              dense_aperture = false;
};

struct SkyClock {
    std::uint32_t date = 20260320U; // Gregorian YYYYMMDD, 1900–2100 inclusive.
    float         hours = 12.0F;
    float         latitude_degrees = 35.0F;
    float         longitude_degrees = 0.0F;
    float         utc_offset_hours = 0.0F;
    float         sun_lux = 4.0F;
    float         moon_lux = 0.1F;
    float         minutes_per_second = 12.0F;
    bool          playing = false;

    bool operator==(SkyClock const&) const = default;
};

// Civil date at local midnight, in days from 1970-01-01. Time changes use the same calendar for steps and playback.
[[nodiscard]] std::int64_t sky_clock_days(std::uint32_t date);
// The returned playback state stops at the upper calendar limit.
[[nodiscard]] SkyClock advance_sky_clock(SkyClock clock, double minutes);

enum class EnvironmentSource { None, ProceduralAtmosphere, Texture, SolidColor };
std::string_view environment_source_key(EnvironmentSource source);
EnvironmentSource parse_environment_source(std::string_view key);

struct Environment {
    float                   strength = 1; // cd/m² per source unit.
    float                   yaw_degrees = 0;
    assets::AssetId         texture;
    float                   pitch_degrees = 0;
    float                   roll_degrees = 0;
    std::optional<SkyClock> sky_clock{};
    float                   aerial_strength = 0;
    float                   fog_density_per_m = 0;
    float                   fog_base_height_m = 0;
    float                   fog_height_falloff_m = 12;
    float                   fog_range_m = 1000;
    EnvironmentSource       source = EnvironmentSource::None;
    ProceduralSkyParameters procedural_sky{};
    std::array<float, 3>    solid_color{.2F, .2F, .2F};

    [[nodiscard]] constexpr EnvironmentSource sky_source() const { return texture ? EnvironmentSource::Texture : source; }

    bool operator==(Environment const&) const = default;
};

struct MaterialSlotOverride {
    std::string     slot;
    assets::AssetId material;
    bool operator==(MaterialSlotOverride const&) const = default;
};

struct TerrainRegion {
    int x = 0, z = 0;
    bool operator==(TerrainRegion const&) const = default;
};

struct StaticMeshComponent {
    assets::AssetId                   mesh;
    std::vector<MaterialSlotOverride> materials{};
    bool                              visible = true;
    bool                              casts_shadows = true;
    bool                              collision_enabled = true;
    std::optional<TerrainRegion>      terrain_region{};
    // The parent is the supporting placement. Keep the unmodified local pose as the fallback over holes.
    std::optional<float> anchor_height_m{};
    bool operator==(StaticMeshComponent const&) const = default;
};

struct TerrainComponent {
    // The shared data asset ID is stored in surface.mesh. Local data has no catalog entry.
    StaticMeshComponent                            surface;
    std::shared_ptr<assets::StaticMeshAsset const> local{};
    bool operator==(TerrainComponent const&) const = default;
};

// Geometry backends consume the common material, visibility and collision settings.
class EntityWorld;
StaticMeshComponent const* geometry_component(EntityWorld const& graph, EntityId entity);

enum class LightKind { Point, Spot, Directional, Area };

constexpr bool is_local_light(LightKind const kind) {
    return kind == LightKind::Point || kind == LightKind::Spot || kind == LightKind::Area;
}

struct LightComponent {
    LightKind       kind = LightKind::Point;
    LightProperties properties{}; // Lux for directional lights, candela for local lights.
    bool operator==(LightComponent const& other) const {
        auto const& a = properties;
        auto const& b = other.properties;
        return kind == other.kind && a.color.x == b.color.x && a.color.y == b.color.y && a.color.z == b.color.z &&
               a.intensity == b.intensity && a.range == b.range && a.inner_degrees == b.inner_degrees &&
               a.outer_degrees == b.outer_degrees && a.shadows == b.shadows && a.width_m == b.width_m && a.height_m == b.height_m &&
               a.ellipse == b.ellipse && a.dense_aperture == b.dense_aperture;
    }
};

struct ColliderComponent {
    enum class Kind { Box, Sphere, Mesh };

    Kind              kind = Kind::Box;
    DirectX::XMFLOAT3 dimensions_m{1, 1, 1};
    assets::AssetId   mesh;
    bool operator==(ColliderComponent const& other) const {
        return kind == other.kind && mesh == other.mesh && dimensions_m.x == other.dimensions_m.x &&
               dimensions_m.y == other.dimensions_m.y && dimensions_m.z == other.dimensions_m.z;
    }
};

struct ScriptComponent {
    std::filesystem::path source;
    bool operator==(ScriptComponent const&) const = default;
};

struct VisibilityComponent {
    bool visible = true;
    bool operator==(VisibilityComponent const&) const = default;
};

// A layer's name and durable identity belong to the owning entity. Membership
// is independent of transform parenting and remaps with linked Scene placements.
struct DataLayerComponent {
    bool active = true;
    bool operator==(DataLayerComponent const&) const = default;
};

struct LayerMembershipComponent {
    EntityId layer = 0;
    bool operator==(LayerMembershipComponent const&) const = default;
};

struct ClothPanelComponent {
    float width_m = 2.F;
    float height_m = 2.F;
    float wind_mps2 = 4.F;
    bool operator==(ClothPanelComponent const&) const = default;
};

struct ParticleEmitterComponent {
    std::uint32_t seed = 17;
    std::uint32_t rate = 12;
    bool          prewarm = true;
    float         lifetime_s = 3.F;
    float         radius_m = 0.015F;
    float         width_m = 3.F;
    float         wind_x_mps = 0.35F;
    float         wind_z_mps = 0.F;
    float         scatter_mps = 0.25F;
    float         rise_mps = -0.65F;
    float         gravity_mps2 = 0.25F;
    float         red = 0.85F;
    float         green = 0.92F;
    float         blue = 1.F;
    float         luminance = 0.F;
    bool operator==(ParticleEmitterComponent const&) const = default;
};

struct AnimationPlayerComponent {
    assets::AssetId source;
    std::uint32_t   clip = 0;
    float           time_seconds = 0;
    float           speed = 1;
    bool            playing = true;
    bool            loop = true;
    bool operator==(AnimationPlayerComponent const&) const = default;
};

struct AnimationNodeComponent {
    std::uint32_t index = 0;
    // Mesh-instance children can share morph state without inheriting the
    // source node's animated transform a second time.
    bool                              apply_transform = true;
    std::optional<std::vector<float>> morph_weights{};
    bool operator==(AnimationNodeComponent const&) const = default;
};

#ifdef TAJS_SCENE_TEST_COMPONENT
struct TestLinkComponent {
    assets::AssetId asset{};
    EntityId        target = 0;
    int             weight = 0;
    bool operator==(TestLinkComponent const&) const = default;
};
#define TAJS_SCENE_TEST_TYPES(X) X(TestLink, TestLinkComponent, test_link, "test-link", "Test Link", Test)
#else
#define TAJS_SCENE_TEST_TYPES(X)
#endif

// Family, pool value, persistent field, command key, display name, authoring policy.
// The persistent field is a wire identifier. Reordering entries never changes its meaning.
#define TAJS_SCENE_COMPONENTS(X) \
    X(StaticMesh, StaticMeshComponent, static_mesh, "static-mesh", "Static Mesh Component", Standard) \
    X(Terrain, TerrainComponent, terrain, "terrain", "Terrain", Standard) \
    X(Light, LightComponent, light, "light", "Light", Light) \
    X(Camera, CameraComponent, camera, "camera", "Camera", Active) \
    X(Environment, Environment, environment, "environment", "Environment", Active) \
    X(Collider, ColliderComponent, collider, "collider", "Collider", Standard) \
    X(Script, ScriptComponent, script, "script", "Script Reference", Standard) \
    X(Visibility, VisibilityComponent, visibility, "visibility", "Visibility", Hidden) \
    X(DataLayer, DataLayerComponent, data_layer, "data-layer", "Data Layer", Standard) \
    X(LayerMembership, LayerMembershipComponent, layer_membership, "layer-membership", "Layer Membership", Hidden) \
    X(ParticleEmitter, ParticleEmitterComponent, particle_emitter, "particle-emitter", "Particle Emitter", Standard) \
    X(ClothPanel, ClothPanelComponent, cloth_panel, "cloth-panel", "Cloth Panel", Standard) \
    X(AnimationPlayer, AnimationPlayerComponent, animation_player, "animation-player", "Animation Player", Standard) \
    X(AnimationNode, AnimationNodeComponent, animation_node, "animation-node", "Animation Node", Standard) \
    TAJS_SCENE_TEST_TYPES(X)

// A detached transaction value. Live data resides only in typed ECS pools.
struct EntityComponents {
#define TAJS_DECLARE_VALUE(Family, T, Field, Key, Label, Policy) std::optional<T> Field{};
    TAJS_SCENE_COMPONENTS(TAJS_DECLARE_VALUE)
#undef TAJS_DECLARE_VALUE
    bool operator==(EntityComponents const&) const = default;
};

template <class T> struct AuthoredComponent;

template <class T> struct FieldDefaults {
    using AssetField = std::pair<std::string_view, assets::AssetId T::*>;
    using EntityField = std::pair<std::string_view, EntityId T::*>;
    static constexpr auto asset_fields() { return std::array<AssetField, 0>{}; }
    static constexpr auto entity_fields() { return std::array<EntityField, 0>{}; }
};
template <class T> struct ComponentFields : FieldDefaults<T> {};
template <> struct ComponentFields<VisibilityComponent> : FieldDefaults<VisibilityComponent> {
    static constexpr auto scalar_fields() { return std::make_tuple(std::pair{"visible", &VisibilityComponent::visible}); }
};
template <> struct ComponentFields<DataLayerComponent> : FieldDefaults<DataLayerComponent> {
    static constexpr auto scalar_fields() { return std::make_tuple(std::pair{"active", &DataLayerComponent::active}); }
};
template <> struct ComponentFields<LayerMembershipComponent> : FieldDefaults<LayerMembershipComponent> {
    static constexpr auto scalar_fields() { return std::tuple{}; }
    static constexpr auto entity_fields() { return std::array{EntityField{"layer", &LayerMembershipComponent::layer}}; }
};
template <> struct ComponentFields<ClothPanelComponent> : FieldDefaults<ClothPanelComponent> {
    static constexpr auto scalar_fields() {
        using P = ClothPanelComponent;
        return std::make_tuple(std::pair{"width_m", &P::width_m}, std::pair{"height_m", &P::height_m},
                               std::pair{"wind_mps2", &P::wind_mps2});
    }
};
template <> struct ComponentFields<ParticleEmitterComponent> : FieldDefaults<ParticleEmitterComponent> {
    static constexpr auto scalar_fields() {
        using P = ParticleEmitterComponent;
        return std::make_tuple(std::pair{"seed", &P::seed}, std::pair{"rate", &P::rate}, std::pair{"prewarm", &P::prewarm},
                               std::pair{"lifetime_s", &P::lifetime_s}, std::pair{"radius_m", &P::radius_m},
                               std::pair{"width_m", &P::width_m}, std::pair{"wind_x_mps", &P::wind_x_mps},
                               std::pair{"wind_z_mps", &P::wind_z_mps}, std::pair{"scatter_mps", &P::scatter_mps},
                               std::pair{"rise_mps", &P::rise_mps}, std::pair{"gravity_mps2", &P::gravity_mps2}, std::pair{"red", &P::red},
                               std::pair{"green", &P::green}, std::pair{"blue", &P::blue}, std::pair{"luminance", &P::luminance});
    }
};
template <> struct ComponentFields<ColliderComponent> : FieldDefaults<ColliderComponent> {
    static constexpr auto asset_fields() { return std::array{AssetField{"mesh", &ColliderComponent::mesh}}; }
};
template <> struct ComponentFields<Environment> : FieldDefaults<Environment> {
    static constexpr auto asset_fields() { return std::array{AssetField{"texture", &Environment::texture}}; }
};
template <> struct ComponentFields<AnimationPlayerComponent> : FieldDefaults<AnimationPlayerComponent> {
    static constexpr auto asset_fields() { return std::array{AssetField{"source", &AnimationPlayerComponent::source}}; }
};
#ifdef TAJS_SCENE_TEST_COMPONENT
template <> struct ComponentFields<TestLinkComponent> : FieldDefaults<TestLinkComponent> {
    static constexpr auto scalar_fields() { return std::make_tuple(std::pair{"weight", &TestLinkComponent::weight}); }
    static constexpr auto asset_fields() { return std::array{AssetField{"asset", &TestLinkComponent::asset}}; }
    static constexpr auto entity_fields() { return std::array{EntityField{"target", &TestLinkComponent::target}}; }
};
#endif

#define TAJS_DESCRIBE_VALUE(Family, T, Field, Key, Label, Policy) \
    template<> struct AuthoredComponent<T> : ComponentFields<T> { \
        using type = T; \
        static constexpr auto member = &EntityComponents::Field; \
        static constexpr std::string_view field = #Field; \
        static constexpr std::string_view key = Key; \
        static constexpr std::string_view label = Label; \
    };
TAJS_SCENE_COMPONENTS(TAJS_DESCRIBE_VALUE)
#undef TAJS_DESCRIBE_VALUE

template <class F> constexpr void for_each_authored_component(F&& visit) {
#define TAJS_VISIT_VALUE(Family, T, Field, Key, Label, Policy) visit(AuthoredComponent<T>{});
    TAJS_SCENE_COMPONENTS(TAJS_VISIT_VALUE)
#undef TAJS_VISIT_VALUE
}

inline constexpr std::size_t authored_component_count = [] {
    std::size_t count = 0;
    for_each_authored_component([&](auto) { ++count; });
    return count;
}();

void remap_component_entities(EntityComponents& components, std::unordered_map<EntityId, EntityId> const& mapping,
                              bool require_mapped = false);
std::string scene_binding_field(std::string_view component, std::string_view field);
void validate_authored_component(EntityWorld const& graph, EntityId id, EntityComponents const& components);

struct EntityRecord {
    std::string         name;
    DirectX::XMFLOAT3   position{};
    EntityId            id = 0;     // Unassigned until the object is added to a document.
    EntityId            parent = 0; // Zero is the document root.
    DirectX::XMFLOAT4X4 local_basis{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    // Retains the chosen Euler representation across axis edits and saves.
    std::optional<DirectX::XMFLOAT3>   authored_rotation_degrees{};
    std::optional<DirectX::XMFLOAT3>   authored_scale{};
    EntityComponents                   components{};
    std::optional<LinkedSceneInstance> composition{};
};

inline constexpr DirectX::XMFLOAT3 default_directional_color{2.73F, 2.36F, 1.82F};

constexpr float rec709_luminance(DirectX::XMFLOAT3 color) { return 0.2126F * color.x + 0.7152F * color.y + 0.0722F * color.z; }

inline constexpr float default_directional_intensity = rec709_luminance(default_directional_color);
constexpr float        local_light_marker_radius = 0.25F;
struct NameComponent {
    std::string value;
};

struct TransformComponent {
    DirectX::XMFLOAT3                position{};
    DirectX::XMFLOAT4X4              local_basis{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    std::optional<DirectX::XMFLOAT3> authored_rotation_degrees{};
    std::optional<DirectX::XMFLOAT3> authored_scale{};
};

struct ParentComponent {
    EntityId entity = 0;
};

struct PersistentIdentity {
    EntityId id = 0;
};

class EntityWorld;
struct TransformSnapshot;

// Reuses an immutable evaluated hierarchy until transforms, parents, identity or
// ordering change. Consumers share snapshots without copying matrices or ID maps.
class TransformSystem {
public:
    TransformSystem() = default;
    // Copies have a new registry epoch. They cannot consume the old cursor.
    TransformSystem(TransformSystem const&) {}
    TransformSystem& operator=(TransformSystem const&) {
        snapshot_.reset();
        cursor_ = {};
        evaluations_ = 0;
        return *this;
    }
    [[nodiscard]] std::uint64_t evaluation_count() const {
        std::scoped_lock lock(mutex_);
        return evaluations_;
    }

private:
    friend class EntityTransforms;
    std::shared_ptr<TransformSnapshot const> evaluate(EntityWorld const& world);
    mutable std::mutex                       mutex_;
    std::shared_ptr<TransformSnapshot const> snapshot_;
    ecs::ChangeCursor                        cursor_{};
    std::uint64_t                            evaluations_ = 0;
};

// The editor, previews, headless authoring and runtime own this same native ECS world.
// Document order and persistent IDs are independent of component-pool ordering and
// generation-checked runtime handles. EntityRecord is a detached value, never storage.
class EntityWorld {
public:
    EntityWorld() = default;
    EntityWorld(EntityWorld const&) = default;
    EntityWorld& operator=(EntityWorld const&);
    // Preserve the registry's throwing lifetime and query/patch guard contract.
    EntityWorld(EntityWorld&& other) noexcept(false);
    EntityWorld& operator=(EntityWorld&&) noexcept(false);
    void swap(EntityWorld& other) noexcept(false);

    [[nodiscard]] std::span<EntityId const> entities() const { return order_; }
    [[nodiscard]] std::size_t size() const { return order_.size(); }
    [[nodiscard]] bool empty() const { return order_.empty(); }
    void reserve(std::size_t count);
    [[nodiscard]] bool contains(EntityId id) const { return locations_.contains(id); }
    [[nodiscard]] std::optional<std::size_t> index(EntityId id) const;
    [[nodiscard]] EntityRecord record(EntityId id) const;
    [[nodiscard]] EntityRecord record_at(std::size_t index) const { return record(order_.at(index)); }
    [[nodiscard]] std::vector<EntityRecord> records() const;
    EntityId insert(EntityRecord entity);
    void replace(EntityRecord entity);
    bool erase(EntityId entity);
    void replace_all(std::vector<EntityRecord> entities);
    void reorder(std::span<EntityId const> entities);
    [[nodiscard]] ecs::Entity handle(EntityId id) const;
    [[nodiscard]] EntityId persistent_id(ecs::Entity entity) const;
    [[nodiscard]] ecs::World const& registry() const { return registry_; }
    [[nodiscard]] TransformSystem const& transform_system() const { return transforms_; }

    template <class T> [[nodiscard]] T const& get(EntityId id) const { return registry_.get<T>(handle(id)); }

    template <class T> [[nodiscard]] T const* try_get(EntityId id) const { return registry_.try_get<T>(handle(id)); }

    template <class T> [[nodiscard]] bool has(EntityId id) const { return try_get<T>(id) != nullptr; }

    template <class T> T const& set(EntityId id, T value) {
        if constexpr (std::is_same_v<T, PersistentIdentity>) {
            if (value.id != id) {
                throw std::invalid_argument("An entity's persistent identity cannot be changed.");
            }
        }
        return registry_.set<T>(handle(id), std::move(value));
    }

    template <class T, class Function> void patch(EntityId id, Function&& edit) {
        registry_.patch<T>(handle(id), [&](T& value) {
            std::invoke(std::forward<Function>(edit), value);
            if constexpr (std::is_same_v<T, PersistentIdentity>) {
                if (value.id != id) {
                    throw std::invalid_argument("An entity's persistent identity cannot be changed.");
                }
            }
        });
    }

    template <class T> bool remove(EntityId id) {
        static_assert(!std::is_same_v<T, PersistentIdentity> && !std::is_same_v<T, NameComponent> &&
                          !std::is_same_v<T, TransformComponent> && !std::is_same_v<T, ParentComponent>,
                      "Scene identity, name, transform and parent are required components.");
        return registry_.remove<T>(handle(id));
    }

    // Query callbacks are borrowed and repeatedly invoked as lvalues.
    template <class... T, class Function> void each(Function&& visit) const { // NOLINT(cppcoreguidelines-missing-std-forward)
        registry_.each<T...>(
            [&](ecs::Entity entity, T const&... values) { std::invoke(visit, registry_.get<PersistentIdentity>(entity).id, values...); });
    }

    EntityId                  next_entity_id = 1;
    std::vector<SceneBinding> bindings{};
    // Expanded Composition members are live entities; projection metadata controls saving.
    bool scene_projection = false;

private:
    friend void remove_entity(EntityWorld& document, EntityId entity);
    friend class EntityTransforms;

    struct Location {
        std::uint32_t slot;
        std::size_t   order;
    };
    void prepare_record(ecs::Entity entity, EntityRecord const& value);
    void commit_record(ecs::Entity entity, EntityRecord value);

    ecs::World                             registry_;
    std::vector<EntityId>                  order_;
    std::unordered_map<EntityId, Location> locations_;
    mutable TransformSystem                transforms_;
};

// An evaluated snapshot indexed in document order. Object dimensions and imported
// mesh geometry are separate from the transforms inherited by child nodes.
enum class TransformValidation { Invertible, FiniteAffine };

class EntityTransforms {
public:
    explicit EntityTransforms(EntityWorld const& document, TransformValidation validation = TransformValidation::Invertible);
    // Evaluate a proposed hierarchy edit without publishing it.
    EntityTransforms(EntityWorld const& document, EntityId edited, TransformComponent const& transform, EntityId parent,
                     TransformValidation validation = TransformValidation::Invertible);
    [[nodiscard]] std::optional<std::size_t> index(EntityId id) const;
    [[nodiscard]] DirectX::XMMATRIX world(std::size_t index) const;
    [[nodiscard]] DirectX::XMFLOAT3 position(std::size_t index) const;

private:
    friend class TransformSystem;
    std::shared_ptr<TransformSnapshot const> snapshot_;
};

EntityId allocate_entity_id(EntityWorld& document);
bool set_layer_active(EntityWorld& document, EntityId layer, bool active);
bool assign_data_layer(EntityWorld& document, EntityId entity, EntityId layer); // Zero removes membership.
bool entity_layer_active(EntityWorld const& document, EntityId entity);
void require_unreferenced_layer(EntityWorld const& document, EntityId layer);
// Local visibility is inherited by visual descendants. Camera selection remains usable.
bool entity_visible(EntityWorld const& document, EntityId entity);
void reparent(EntityWorld& document, EntityId entity, EntityId parent);
void remove_entity(EntityWorld& document, EntityId entity);
void set_world_position(EntityWorld& document, EntityId entity, DirectX::XMFLOAT3 position);
void set_world_view(EntityWorld& document, EntityId entity, Camera const& view);

enum class TransformSpace { Local, World };

struct TransformValues {
    DirectX::XMFLOAT3 rotation_degrees;
    DirectX::XMFLOAT3 scale;
};

// Decompose the editable values without discarding any shear in the authored basis.
TransformValues local_transform_values(EntityRecord const& object);
TransformValues local_transform_values(TransformComponent const& transform);
bool set_local_rotation_axis(EntityWorld& document, EntityId entity, unsigned axis, float degrees);
bool set_local_scale_axis(EntityWorld& document, EntityId entity, unsigned axis, float scale);
void rotate_entity(EntityWorld& document, EntityId entity, unsigned axis, float degrees, TransformSpace space);
void scale_entity(EntityWorld& document, EntityId entity, DirectX::XMFLOAT3 factors, TransformSpace space);
DirectX::XMMATRIX transform_orientation(DirectX::FXMMATRIX affine);
// Optical components ignore scale. Missing axes in a collapsed evaluated pose
// use surviving axes, then a deterministic orthonormal frame if none survive.
DirectX::XMMATRIX direction_orientation(DirectX::FXMMATRIX affine);
// Camera, spot and directional components use the entity's local +Z axis.
DirectX::XMMATRIX forward_rotation(DirectX::FXMVECTOR forward);
void validate_camera_clip(Camera const& camera);
void validate_camera_clip(CameraComponent const& camera);
void validate_light(LightKind kind, LightProperties const& light);
void validate_particle_emitter(ParticleEmitterComponent const& emitter);
void validate_cloth_panel(ClothPanelComponent const& panel);
void validate_environment(Environment const& environment);
EntityTransforms validate_graph(EntityWorld const& document, TransformValidation validation = TransformValidation::Invertible);

struct MeshSlotReference {
    assets::AssetId mesh;
    std::string     slot;
    EntityId        entity;
    assets::AssetId material;
};

struct GraphReferences {
    std::vector<assets::AssetId>   dependencies;
    std::vector<MeshSlotReference> mesh_slots;
};

void validate_components(EntityWorld const& graph);
std::vector<assets::AssetId> entity_asset_references(EntityRecord const& entity);
std::vector<assets::AssetId> scene_override_references(LinkedSceneInstance const& instance);
void validate_scene_instance(LinkedSceneInstance const& instance);
std::vector<assets::AssetId> graph_asset_references(EntityWorld const& graph);
GraphReferences graph_references(EntityWorld const& graph);
EntityWorld capture_subgraph(EntityWorld const& graph, EntityId root);
EntityId place_mesh(EntityWorld& graph, assets::AssetId mesh, std::string name, DirectX::XMFLOAT3 position = {}, EntityId parent = 0);
void set_material_slot(EntityWorld& graph, EntityId entity, std::string_view slot, assets::AssetId material);
} // namespace tajs::scene
