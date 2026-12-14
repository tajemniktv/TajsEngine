#pragma once

#include "engine/scene/cloth.h"
#include "engine/scene/document.h"
#include "engine/scene/world_cells.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace tajs::assets {
class AssetDatabase;
struct StaticMeshAsset;
}

namespace tajs::physics {
using CollisionLayer = std::uint8_t;
struct CharacterSettings {
    float          radius_m = .3F;
    float          height_m = 1.8F;
    float          step_m = .3F;
    float          slope_degrees = 45.F;
    CollisionLayer layer = 1;
};
using CharacterId = std::uint32_t;
using BodyId = std::uint32_t;
using TriggerId = std::uint32_t;
struct TriggerEvent {
    TriggerId trigger;
    BodyId    body;
    bool      entered;
};
struct CharacterTriggerEvent {
    TriggerId   trigger;
    CharacterId character;
    bool        entered;
};

// Owns one transient physics scene. Positions and dimensions use world metres.
// A host calls step once per LevelSimulation fixed tick; no authored data is modified.
class PhysicsWorld {
public:
    PhysicsWorld(scene::SceneDocument const& level, assets::AssetDatabase const& database, DirectX::XMFLOAT3 focus = {},
                 std::size_t budget_bytes = scene::default_world_cell_budget);
    ~PhysicsWorld();
    PhysicsWorld(PhysicsWorld const&) = delete;
    PhysicsWorld& operator=(PhysicsWorld const&) = delete;

    void update_streaming(DirectX::XMFLOAT3 focus);
    // Logical resident terrain mesh bytes, not Jolt's allocated memory.
    [[nodiscard]] std::size_t resident_terrain_bytes() const;
    // Snapshot the pinned panels after all fixed ticks for the current frame.
    [[nodiscard]] std::vector<scene::ClothPose> cloth_poses() const;
    // Layers 1-15 are moving layers; layer 0 is reserved for authored static collision.
    void set_layers_collide(CollisionLayer a, CollisionLayer b, bool enabled);
    CharacterId create_character(DirectX::XMFLOAT3 foot_position, CharacterSettings settings = {});
    void set_character_velocity(CharacterId character, DirectX::XMFLOAT3 horizontal_velocity);
    [[nodiscard]] DirectX::XMFLOAT3 character_position(CharacterId character) const;
    [[nodiscard]] bool character_grounded(CharacterId character) const;
    BodyId create_dynamic_box(DirectX::XMFLOAT3 center, DirectX::XMFLOAT3 dimensions_m, float mass_kg = 1.F, CollisionLayer layer = 1);
    struct SegmentHit {
        float                 fraction;
        scene::EntityId       entity;
        std::optional<BodyId> dynamic_body;
    };
    [[nodiscard]] std::optional<SegmentHit> cast_segment(DirectX::XMFLOAT3 start, DirectX::XMFLOAT3 end) const;
    BodyId create_dynamic_mesh(assets::StaticMeshAsset const& mesh, DirectX::XMFLOAT3 origin, float mass_kg = 1.F,
                               CollisionLayer layer = 1);
    void set_body_velocity(BodyId body, DirectX::XMFLOAT3 velocity_mps);
    void set_body_friction(BodyId body, float coefficient);
    [[nodiscard]] DirectX::XMFLOAT3 body_velocity(BodyId body) const;
    [[nodiscard]] DirectX::XMFLOAT3 body_position(BodyId body) const;
    void fix_bodies(BodyId first, BodyId second);
    TriggerId create_trigger_box(DirectX::XMFLOAT3 center, DirectX::XMFLOAT3 dimensions_m);
    [[nodiscard]] std::vector<TriggerEvent> take_trigger_events();
    [[nodiscard]] std::vector<CharacterTriggerEvent> take_character_trigger_events();
    void step(float fixed_seconds);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace tajs::physics
