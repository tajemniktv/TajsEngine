#pragma once

#include "engine/assets/mesh_asset.h"
#include "engine/scene/components.h"

#include <chrono>
#include <span>

namespace tajs::assets {
struct ClusteredMesh;
}

namespace tajs::scene {
class AnimationSystem;
struct ClothPose;
// Stable across draw compaction, atlas reordering and transform updates.
// The mesh and pose are checked separately when reusing geometry or motion.
struct EvaluatedSurfaceKey {
    EntityId entity;
    EntityId foliage_owner;
    unsigned primitive;
    unsigned page;
    bool operator==(EvaluatedSurfaceKey const&) const = default;
};

// Actual backing of a published camera row, independent of the requested LOD.
enum class PageResidency : unsigned char { Unpaged = 0, Pinned = 1, Detail = 2 };

// Independent eligibility of a physical representation. Ordinary source
// geometry is available to every reader. Demand is resolved per view.
struct GeometryReaders {
    bool camera = true, caster = true, rays = true;
    bool operator==(GeometryReaders const&) const = default;
};

struct EvaluatedStaticMeshSection {
    std::shared_ptr<assets::MeshAsset const>            mesh;
    DirectX::XMFLOAT4X4                                 transform;
    assets::SurfaceMaterial                             material;
    Bounds                                              bounds;
    EntityId                                            id = 0;
    unsigned                                            primitive = 0;
    bool                                                authored_outward_normals = false;
    bool                                                casts_shadows = true;
    std::shared_ptr<assets::TerrainChunkGeometry const> terrain_lods{};
    float                                               terrain_lod_error_pixels = 0;
    EntityId                                            foliage_owner = 0;
    unsigned                                            static_mesh_lod = 0;
    std::shared_ptr<assets::ClusteredMesh const>        mesh_clusters{};
    // Derived renderer rows retain their authored primitive. Page zero
    // denotes an ordinary section. Only exact rows have a source face map.
    unsigned                                     mesh_page = 0;
    PageResidency                                page_residency = PageResidency::Unpaged;
    std::shared_ptr<std::vector<unsigned> const> source_triangles{};

    GeometryReaders readers{};
    [[nodiscard]] bool map_caster() const { return readers.caster && casts_shadows; }
    [[nodiscard]] GeometryReaders membership() const { return {readers.camera, map_caster(), readers.rays}; }

    unsigned animation_source_row = 0;
    // Tessellation consumes the height request. Keep its evaluated provenance.
    bool displaced = false;

    [[nodiscard]] EvaluatedSurfaceKey surface_key() const { return {id, foliage_owner, primitive, mesh_page}; }

    // Geometry with authored outward normals retains those normals on either side.
    [[nodiscard]] bool accepts_back_faces() const { return authored_outward_normals || material.double_sided; }

    [[nodiscard]] bool fiber_surface() const {
        return material.hair && mesh && mesh->shading != assets::MeshShading::Unlit && mesh->topology == assets::MeshTopology::Triangles;
    }

    // The fiber workflow replaces the substrate and its optical boundaries.
    [[nodiscard]] bool null_interface() const { return material.null_interface && !fiber_surface(); }
};

struct EvaluatedLightProperties : LightProperties {
    DirectX::XMFLOAT3 direction{0.0F, 0.0F, 1.0F};
};

enum class CelestialBody { None, Sun, Moon };

struct EvaluatedLight {
    EntityId                 entity = 0;
    LightKind                kind = LightKind::Point;
    DirectX::XMFLOAT3        position{};
    EvaluatedLightProperties properties;
    CelestialBody            celestial = CelestialBody::None;
};

struct ViewAtmosphere {
    float aerial_strength = 0;
    float rayleigh_density = 0;
    float mie_density = 0;
    float observer_altitude_m = 0;
    float fog_density_per_m = 0;
    float fog_base_height_m = 0;
    float fog_height_falloff_m = 12;
    float fog_range_m = 1000;

    bool operator==(ViewAtmosphere const&) const = default;
};

struct CelestialSky {
    // World-space source directions. Source illuminance drives atmospheric scattering through twilight.
    assets::ProceduralSkySun sun;
    assets::ProceduralSkySun moon{.illuminance = 0.0F};
    float                    sun_direct_illuminance = 0;
    float                    moon_direct_illuminance = 0;
    float                    moon_phase = 0;
    float                    sun_altitude_sine = 0; // Relative to the local atmosphere horizon.
    SkyClock                 clock{};               // Retain source settings to distinguish edits from continuous playback.
    double                   elapsed_hours = 12;

    bool operator==(CelestialSky const&) const = default;
};

CelestialSky evaluate_sky_clock(SkyClock const& clock);

struct EvaluatedEnvironment {
    float                                            strength = 1;
    float                                            yaw_degrees = 0;
    assets::AssetId                                  texture;
    std::shared_ptr<std::vector<std::uint8_t> const> encoded;
    // Inverse orientation excluding the legacy yaw control, in xyzw order.
    std::array<float, 4>                                 world_to_environment{0, 0, 0, 1};
    std::shared_ptr<assets::ImageBasedEnvironment const> image_based{};
    ViewAtmosphere                                       atmosphere{};
    std::optional<CelestialSky>                          celestial{};
    std::optional<assets::ProceduralSkyParameters>       sky{};

    bool operator==(EvaluatedEnvironment const&) const = default;
};

struct RenderCellSource;
struct ParticleBatch;
// Includes nonresident sections. The immutable source owns the returned rows.
std::span<EvaluatedStaticMeshSection const> render_cell_sections(RenderCellSource const& source);

// Shared identity guarantees unchanged static sections for consecutive animation poses.
struct AnimationLayout {
    std::vector<std::size_t> dynamic_sections;
};

struct AnimationExtraction;

struct RenderWorldSnapshot {
    std::vector<EvaluatedStaticMeshSection> sections;
    std::vector<EvaluatedLight>             lights;
    Camera                                  camera;
    EvaluatedEnvironment                    environment;
    Bounds                                  bounds{.min = {-1, -1, -1}, .max = {1, 1, 1}};
    std::shared_ptr<RenderCellSource const> cell_source{};
    std::vector<EntityId>                   excluded_cells{};
    // Proxies are visual only. Their owners remain excluded for physics and shadow coverage.
    bool                  terrain_cell_proxies = false;
    std::vector<EntityId> proxy_cells{};
    std::size_t           resident_proxy_bytes = 0;
    float                 proxy_maximum_error_m = 0;
    std::size_t           resident_terrain_bytes = 0;
    std::size_t           resident_cell_bytes = 0;
    std::size_t           resident_cell_count = 0;
    EntityId              camera_entity = 0;
    // Explicit raster-only publication. Call materialize_particles() before
    // CPU picking or other consumers that need exact section transforms.
    std::shared_ptr<ParticleBatch const>   particle_batch{};
    std::shared_ptr<AnimationLayout const> animation_layout{};
};

// Refresh only celestial lighting and sky inputs. Geometry and streaming data remain shared.
void update_sky_clock(RenderWorldSnapshot& world, SkyClock const& clock);

struct CameraViewSelection {
    // Unspecified uses the Scene runtime camera. Zero leaves the view to the host.
    std::optional<EntityId> entity{};
    CameraClipping          clipping{};
    // Hide these subtrees in this view after pose evaluation. Their clocks,
    // transform dependencies and participation in other views stay intact.
    std::span<EntityId const> hidden{};
};

// Republish only when moving to a different resident set. The viewport and picking share this snapshot.
bool stream_render_cells(RenderWorldSnapshot& world, DirectX::XMFLOAT3 focus, std::size_t budget_bytes);
bool stream_render_cells(RenderWorldSnapshot& world, DirectX::XMFLOAT3 focus);
enum class ParticleExtraction { Sections, Compact };
RenderWorldSnapshot extract_render_world(SceneDocument const& document, assets::AssetDatabase const& database = {},
                                         AnimationSystem* animation = nullptr, SkyClock const* playback_clock = nullptr,
                                         CameraViewSelection view = {}, std::chrono::nanoseconds particle_time = {},
                                         std::span<ClothPose const> cloth = {}, ParticleExtraction particles = ParticleExtraction::Sections,
                                         std::shared_ptr<AnimationExtraction>* cache = nullptr);
// Only for pose changes. Re-extract after scene, visibility or asset edits, or on false.
bool update_animation_world(RenderWorldSnapshot& world, AnimationExtraction& cache, assets::AssetDatabase const& database,
                            AnimationSystem& animation, SkyClock const* clock, CameraClipping clipping);
RenderWorldSnapshot extract_render_world(EntityWorld const& graph, assets::AssetDatabase const& database,
                                         AnimationSystem* animation = nullptr);
Bounds evaluated_bounds(RenderWorldSnapshot const& world, EntityId entity, DirectX::XMFLOAT3 position);
} // namespace tajs::scene
