#pragma once

#include "engine/assets/asset_database.h"
#include "engine/scene/animation.h"
#include "engine/scene/render_world.h"

#include <array>
#include <filesystem>
#include <optional>
#include <string_view>

namespace tajs::test::chart {
inline constexpr int   width = 225, height = 97;
inline constexpr float camera_z = -4.F, near_z = .5F, far_z = 8.F;

struct Probe {
    std::string_view name;
    int              x32, y32;
    unsigned         triangle;
    float            z;
    bool             covered;

    std::size_t pixel() const { return static_cast<std::size_t>((height / 2 - y32) * width + width / 2 + x32); }
};

// The native posed corners are A=(-.5,-1,-.5), B=(2.75,-1,0),
// C=(2,1,.5), D=(-1.25,1,0). Each probe is a pixel center 1/32 m apart.
// The interior barycentric weights on ABC or ACD below are specified in eighths.
inline constexpr std::array posed{
    Probe{"ABC (1,5,2), alpha .84375", 69, -16, 0, .0625F, true},
    Probe{"ACD (1,6,1), alpha .59375", 41, 24, 1, .3125F, true},
    Probe{"ABC (6,1,1), alpha .40625", 7, -24, 0, -.3125F, false},
    Probe{"ACD (5,1,2), alpha .25", -12, -8, 1, -.25F, false},
};
inline constexpr std::array rest{
    Probe{"ABC in the bind pose", 16, -16, 0, 0.F, true},
    Probe{"Beyond the bind pose", 69, -16, 0, 0.F, false},
    Probe{"ABC in the bind pose (6,1,1), alpha .40625", -16, -24, 0, 0.F, false},
};

scene::Camera probe_camera();

// Every reader starts from the saved Scene after the source files go offline.
struct Fixture {
    explicit Fixture(std::filesystem::path const& directory, std::string_view name = "chart.glb", bool authored_tangents = false,
                     std::optional<unsigned> hole_column = {});
    scene::SceneDocument const& graph() const;
    assets::StaticMeshAsset const& mesh() const;
    scene::RenderWorldSnapshot evaluate(float seconds);
    scene::RenderWorldSnapshot advance(float elapsed_seconds);
    // Refresh the standalone .gltf with a 7 × 5 mask on transformed UV1,
    // emission on UV0 and a known tilt in the mirrored tangent frame.
    scene::RenderWorldSnapshot reimport_cutout(unsigned hole_column);

    assets::AssetDatabase database;
    assets::AssetId       mesh_id{}, scene_id{};
    scene::EntityId       entity = 0;

private:
    scene::RenderWorldSnapshot update();
    scene::AnimationSystem                      animation_{scene::AnimationSystem::Playback::Manual};
    std::shared_ptr<scene::AnimationExtraction> cache_;
    scene::RenderWorldSnapshot                  world_;
};
} // namespace tajs::test::chart
