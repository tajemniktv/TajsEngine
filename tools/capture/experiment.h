#pragma once

#include "engine/renderer/frame/frame_options.h"
#include "engine/scene/animation.h"
#include "engine/scene/render_world.h"

#include <array>
#include <chrono>
#include <filesystem>
#include <iosfwd>
#include <optional>
#include <string>
#include <vector>

namespace tajs::capture {
struct ExperimentVariant {
    scene::PrimaryVisibility primary = scene::PrimaryVisibility::Raster;
    renderer::Technique      shadows = renderer::Technique::Hard;
    bool operator==(ExperimentVariant const&) const = default;
};

inline constexpr std::array required_outputs{renderer::Output::Lighting, renderer::Output::LinearDepth, renderer::Output::SurfaceId};
inline constexpr std::array diagnostic_outputs{
    renderer::Output::BaseColor, renderer::Output::Normals,          renderer::Output::Uv0,
    renderer::Output::Emission,  renderer::Output::ShadowVisibility, renderer::Output::TriangleIdentity};

struct Experiment {
    assets::AssetId                       scene;
    assets::AssetId                       project{};
    bool                                  working_state = false;
    scene::RenderSettings                 settings;
    scene::Camera                         camera;
    scene::EntityId                       camera_entity = 0;
    std::vector<scene::EntityId>          hidden;
    std::vector<scene::AnimationPlayback> clips;
    std::optional<scene::SkyClock>        sky;
    std::chrono::nanoseconds              particle_time{};
    unsigned                              width = 0, height = 0;
    std::array<ExperimentVariant, 2>      variants{};
    std::vector<renderer::Output>         diagnostics;
    unsigned                              light_slot = 0;
};

// Retain just the Scene's transitive native inputs. Only the publisher can
// see the staging directory. A later run always reloads the durable bytes.
struct PreservedExperiment {
    Experiment            definition;
    assets::AssetDatabase database;
    std::string           identity;
    [[nodiscard]] scene::RenderWorldSnapshot evaluate() const;
};

void preserve_experiment(Experiment const& experiment, assets::AssetDatabase const& database, std::filesystem::path const& directory);
PreservedExperiment load_experiment(std::filesystem::path const& directory);
// Only for the editor that created the new bundle and observed the child exit.
void discard_interrupted_first_run(std::filesystem::path const& directory, unsigned completed_process);

// A matched comparison is an observation, never a correctness verdict.
void run_experiment(std::filesystem::path const& directory, std::filesystem::path const& destination,
                    std::filesystem::path const& executable, std::filesystem::path const& shaders, bool validation,
                    std::wostream* progress = nullptr);
} // namespace tajs::capture
