#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/assets/asset_id.h"

#include <DirectXMath.h>

#include <bitset>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace tajs::scene
    {
    using EntityId = std::uint64_t;

    struct Camera
        {
        static constexpr float near_clip = 0.05F;
        static constexpr float far_clip  = 250.0F;

        DirectX::XMFLOAT3      position{};
        float                  yaw                          = 0;
        float                  pitch                        = 0;
        float                  near_distance_m              = near_clip;
        float                  far_distance_m               = far_clip;
        static constexpr float default_vertical_fov_degrees = 56.25F;
        float                  vertical_fov_degrees         = default_vertical_fov_degrees;

        [[nodiscard]] DirectX::XMVECTOR forward() const;
        [[nodiscard]] DirectX::XMMATRIX view() const;
        [[nodiscard]] DirectX::XMMATRIX projection(float aspect) const;
        void              move(float forward_distance, float right_distance, float up_distance);
        void              turn(float yaw_delta, float pitch_delta);
        };

    struct LocalLight
        {
        DirectX::XMFLOAT3 color{1, 1, 1};
        float             intensity = 120; // Candela.
        float             range     = 12;  // Meters.
        DirectX::XMFLOAT3 direction{0, -1, 0};
        float             inner_degrees = 18;
        float             outer_degrees = 32;
        bool              shadows       = true;
        };

    struct Environment
        {
        float           strength    = 1; // cd/m² per source unit.
        float           yaw_degrees = 0;
        assets::AssetId texture;

        bool operator==(Environment const &) const = default;
        };

    struct MaterialSlotOverride
        {
        std::string     slot;
        assets::AssetId material;
        };

    struct StaticMeshComponent
        {
        assets::AssetId                    mesh;
        std::vector <MaterialSlotOverride> materials{};
        bool                               visible           = true;
        bool                               casts_shadows     = true;
        bool                               collision_enabled = true;
        // Mesh-local placement retains the entity origin and its child transforms.
        DirectX::XMFLOAT3                  scale{1, 1, 1};
        DirectX::XMFLOAT4X4                basis{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        };

    enum class LightKind { Point, Spot, Directional };

    constexpr bool is_local_light(LightKind const kind) { return kind == LightKind::Point || kind == LightKind::Spot; }

    struct LightComponent
        {
        LightKind  kind = LightKind::Point;
        LocalLight properties{}; // Lux for directional lights, candela for local lights.
        };

    struct ColliderComponent
        {
        enum class Kind { Box, Sphere, Mesh };

        Kind              kind = Kind::Box;
        DirectX::XMFLOAT3 dimensions_m{1, 1, 1};
        assets::AssetId   mesh;
        };

    struct ScriptComponent
        {
        std::filesystem::path source;
        };

    struct EntityComponents
        {
        std::optional <StaticMeshComponent> static_mesh;
        std::optional <LightComponent>      light;
        std::optional <Camera>              camera;
        std::optional <Environment>         environment;
        std::optional <ColliderComponent>   collider;
        std::optional <ScriptComponent>     script;
        };

    struct SceneObject
        {
        std::string         name;
        DirectX::XMFLOAT3   position{};
        EntityId            id     = 0; // Unassigned until the object is added to a document.
        EntityId            parent = 0; // Zero is the document root.
        DirectX::XMFLOAT4X4 local_basis{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
        EntityComponents    components{};
        };

    struct RenderSettings
        {
        static constexpr unsigned max_shadow_technique      = 3;
        static constexpr float    min_exposure_ev           = -24;
        static constexpr float    max_exposure_ev           = 24;
        static constexpr float    min_ao_radius             = 0.0001F;
        static constexpr float    max_ao_radius             = 10;
        static constexpr float    min_ao_intensity          = 0;
        static constexpr float    max_ao_intensity          = 6;
        static constexpr float    min_reflection_range      = 0.001F;
        static constexpr float    max_reflection_range      = 100;
        static constexpr float    min_reflection_strength   = 0;
        static constexpr float    max_reflection_strength   = 1;
        static constexpr float    min_shadow_filter_scale   = 0.25F;
        static constexpr float    max_shadow_filter_scale   = 4;
        static constexpr unsigned default_reference_samples = 32;
        static constexpr unsigned default_reference_bounces = 3;
        static constexpr unsigned max_reference_samples     = 4096;
        static constexpr unsigned max_reference_bounces     = 8;
        static constexpr float    min_probe_spacing         = 0.25F;
        static constexpr float    max_probe_spacing         = 32;
        static constexpr float    min_probe_radius          = 0.5F;
        static constexpr float    max_probe_radius          = 128;
        static constexpr float    min_probe_strength        = 0;
        static constexpr float    max_probe_strength        = 4;

        unsigned shadow_technique      = 0;
        bool     ambient_occlusion     = true;
        bool     screen_reflections    = false;
        float    exposure_ev           = 0;
        float    ao_radius             = 1.15f;
        float    ao_intensity          = 2.4f;
        float    reflection_range      = 28;
        float    reflection_strength   = 0.35f;
        float    shadow_filter_scale   = 1;
        bool     gpu_frustum_culling   = true;
        unsigned reference_samples     = default_reference_samples;
        unsigned reference_bounces     = default_reference_bounces;
        bool     ray_ambient_occlusion = false;
        bool     hybrid_reflections    = false;
        bool     temporal_antialiasing = false;
        bool     diffuse_probes        = false;
        float    probe_spacing         = 1.25f;
        float    probe_radius          = 12;
        float    probe_strength        = 1;

        bool operator==(RenderSettings const &) const = default;
        };

    inline constexpr DirectX::XMFLOAT3 default_directional_color{2.73F, 2.36F, 1.82F};

    constexpr float rec709_luminance(DirectX::XMFLOAT3 color)
        {
        return 0.2126F * color . x + 0.7152F * color . y + 0.0722F * color . z;
        }

    inline constexpr float    default_directional_intensity = rec709_luminance(default_directional_color);
    constexpr float           local_light_marker_radius     = 0.25F;
    inline constexpr unsigned render_setting_count          = 19;
    using RenderSettingMask                                 = std::bitset <render_setting_count>;

    struct LevelDocument
        {
        std::vector <SceneObject> objects;
        RenderSettings            render_settings;
        EntityId                  next_entity_id     = 1;
        EntityId                  active_camera      = 0;
        EntityId                  active_environment = 0;
        EntityId                  active_sun         = 0;
        // A new level inherits project settings until an override is authored.
        RenderSettingMask         render_overrides;
        };

    struct Bounds
        {
        DirectX::XMFLOAT3 min;
        DirectX::XMFLOAT3 max;
        };

    // An evaluated snapshot indexed in document order. Object dimensions and imported
    // mesh geometry are separate from the transforms inherited by child nodes.
    class SceneTransforms
        {
        public:
            explicit                    SceneTransforms(LevelDocument const & document);
            [[nodiscard]] std::optional <std::size_t> index(EntityId id) const;
            [[nodiscard]] DirectX::XMMATRIX           world(std::size_t index) const;
            [[nodiscard]] DirectX::XMFLOAT3           position(std::size_t index) const;

        private:
            std::unordered_map <EntityId, std::size_t> indices_;
            std::vector <DirectX::XMFLOAT4X4>          world_;
        };

    LevelDocument create_default_level(Camera camera = {});
    EntityId      allocate_entity_id(LevelDocument & document);
    void          reparent(LevelDocument & document, EntityId entity, EntityId parent);
    void          remove_entity(LevelDocument & document, EntityId entity);
    void          set_world_position(LevelDocument & document, EntityId entity, DirectX::XMFLOAT3 position);

    enum class TransformSpace { Local, World };

    struct TransformValues
        {
        DirectX::XMFLOAT3 rotation_degrees;
        DirectX::XMFLOAT3 scale;
        };

    // Decompose the editable values without discarding any shear in the authored basis.
    TransformValues   local_transform_values(SceneObject const & object);
    bool              set_local_rotation_axis(LevelDocument & document, EntityId entity, unsigned axis, float degrees);
    bool              set_local_scale_axis(LevelDocument & document, EntityId entity, unsigned axis, float scale);
    void              rotate_entity(LevelDocument & document, EntityId entity, unsigned axis, float degrees, TransformSpace space);
    void              scale_entity(LevelDocument & document, EntityId entity, DirectX::XMFLOAT3 factors, TransformSpace space);
    DirectX::XMMATRIX transform_orientation(DirectX::FXMMATRIX affine);
    DirectX::XMMATRIX geometry_transform(StaticMeshComponent const & component, DirectX::FXMMATRIX node_world);
    DirectX::XMMATRIX geometry_transform(SceneObject const & object, DirectX::FXMMATRIX node_world);
    Bounds            mesh_bounds(assets::MeshAsset const & mesh, DirectX::FXMMATRIX transform, bool cylindrical_bounds = false);
    void              validate_camera_clip(Camera const & camera);
    void              validate_light(LightKind kind, LocalLight const & light);
    void              validate_environment(Environment const & environment);
    bool              is_gltf(std::filesystem::path const & path);
    SceneTransforms   validate_scene_metadata(LevelDocument const & document);
    } // namespace tajs::scene
