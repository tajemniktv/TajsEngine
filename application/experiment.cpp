#include "application/commands.h"
#include "application/options.h"

#include "engine/assets/native_asset_codec.h"
#include "engine/platform/native_file_transaction.h"
#include "engine/scene/components.h"
#include "engine/scene/document_validation.h"
#include "engine/scene/scene_instances.h"
#include "tools/capture/experiment.h"
#include "tools/capture/source_model.h"

#include <iostream>

namespace tajs::application {
namespace {
assets::AssetDatabase experiment_scene(std::filesystem::path const& path, capture::Experiment& e) {
    bool const project_file = scene::is_native_project(path);
    if (!project_file && !scene::is_native_scene(path)) {
        throw std::invalid_argument("Start the experiment from a native Scene or a project with a startup Scene.");
    }
    auto const descriptor = project_file ? std::optional(path) : scene::find_native_project(path);
    if (!descriptor) {
        auto const record = assets::decode_native_asset(project::native_files::read_text(path), path.parent_path());
        if (record.kind() != assets::AssetKind::Scene) {
            throw std::invalid_argument("Expected a native Scene.");
        }
        e.scene = record.id;
        return assets::AssetDatabase::from_records({&record, 1});
    }
    scene::NativeProject const project(*descriptor);
    e.project = project.descriptor().id;
    e.settings = project.effective_render_settings();
    e.scene = project.read_scene(project_file ? project.startup_scene() : path).id;
    return assets::AssetDatabase::from_records(project.asset_store().load_closure({&e.scene, 1}));
}

void preserve_scene(Options const& options) {
    auto const&         request = options.capture;
    capture::Experiment e;
    auto const          database = experiment_scene(request.input, e);
    auto const&         scene = database.find(e.scene)->get<assets::SceneAsset>()->graph;
    scene::validate_authored_scene(scene, database);
    std::optional<scene::SceneDocument> resolved;
    auto const& evaluated = scene::needs_scene_resolution(scene) ? resolved.emplace(scene::instantiate_scene(scene, database)) : scene;
    scene::AnimationSystem animation(scene::AnimationSystem::Playback::Manual);
    auto const             world = scene::extract_render_world(evaluated, database, &animation, nullptr,
                                                               {.entity = request.camera_entity, .clipping = e.settings.camera_clipping()});
    if (request.frame_bounds && world.sections.empty()) {
        throw std::invalid_argument("Bounds framing needs a Scene with mesh placements.");
    }
    e.camera = request.frame_bounds ? capture::frame_bounds(world) : world.camera;
    e.camera_entity = request.frame_bounds ? 0 : world.camera_entity;
    e.clips = animation.playback();
    // A fixed procedural sky evaluates at noon without an authored clock.
    if (auto const* environment = scene::authored_environment(evaluated); environment && world.environment.celestial) {
        e.sky = environment->sky_clock;
    }
    e.width = request.width;
    e.height = request.height;
    e.variants[0] = {request.primary_visibility.value_or(e.settings.primary_visibility),
                     request.technique.value_or(e.settings.requested_shadows())};
    auto const a = e.variants[0];
    using enum scene::PrimaryVisibility;
    auto const other = a.primary == Raster ? SoftwareRay : Raster;
    e.variants[1] = {options.compare_primary.value_or(options.compare_shadows ? a.primary : other),
                     options.compare_shadows.value_or(a.shadows)};
    e.diagnostics = options.diagnostics;
    e.light_slot = request.debug_light.value_or(0);
    capture::preserve_experiment(e, database, request.capture_directory);
}
} // namespace

void run_experiment_command(Options const& options) {
    auto const& request = options.capture;
    bool const  create = options.experiment == Options::ExperimentMode::Preserve;
    if (create) {
        preserve_scene(options);
    }
    auto const& input = create ? request.capture_directory : request.input;
    auto const  destination = create ? input / "first" : request.capture_directory;
    capture::run_experiment(input, destination, executable_path(), runtime_assets(), request.validation, &std::wcout);
}
} // namespace tajs::application
