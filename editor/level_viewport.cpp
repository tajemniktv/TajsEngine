#include "engine/core/diagnostics/diagnostics.h"

#include "editor/level_viewport.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace tajs::editor {
using namespace DirectX;

namespace {
bool terrain_proxies(renderer::FrameOptions const& frame) {
    return frame.terrain_cell_proxies && !renderer::frame_uses_path_transport(frame);
}
} // namespace

scene::Camera frame_level_bounds(scene::Bounds const& bounds) {
    scene::Camera camera{.yaw = 0.4F, .pitch = -0.2F};
    auto const    minimum = XMLoadFloat3(&bounds.min);
    auto const    maximum = XMLoadFloat3(&bounds.max);
    auto const    center = minimum * 0.5F + maximum * 0.5F;
    XMFLOAT3      extents{};
    XMStoreFloat3(&extents, maximum * 0.5F - minimum * 0.5F);
    auto const radius = std::hypot(static_cast<double>(extents.x), extents.y, extents.z);
    auto const distance = radius > 0.0 ? radius * 2.7 : 5.0;
    auto const far_distance = distance + radius * 2.0;
    if (std::isfinite(far_distance) && far_distance < std::numeric_limits<float>::max()) {
        camera.near_distance_m = static_cast<float>(std::clamp(distance * 0.01, static_cast<double>(std::numeric_limits<float>::min()),
                                                               static_cast<double>(scene::Camera::near_clip)));
        camera.far_distance_m = static_cast<float>(std::max(far_distance, static_cast<double>(scene::Camera::far_clip)));
        XMStoreFloat3(&camera.position, center - camera.forward() * static_cast<float>(distance));
    } else {
        XMStoreFloat3(&camera.position, center);
    }
    return camera;
}

void LevelViewport::refresh(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState& view,
                            renderer::FrameOptions frame, std::filesystem::path const& shaders,
                            std::shared_ptr<renderer::RenderResources> const& resources) {
    TAJS_PROFILE_SCOPE_CATEGORY("Viewport publication", diagnostics::Category::Scene);
    publication_pending_ = false;
    frame.output = view.render_output();
    auto staged = viewport_scene(document, view.hidden, view.preview_camera);
    auto world = extract_base_world(staged.document(document), database, view);
    if (!view.framed) {
        view.camera = frame_level_bounds(world.bounds);
        if (document.navigation && scene::authored_camera(document)) {
            auto const start = scene::evaluate_scene_camera(document);
            view.camera.position = start.position;
            view.camera.yaw = start.yaw;
            view.camera.pitch = start.pitch;
        }
        view.bookmark = view.camera;
        view.framed = true;
    }
    view.preview_camera = world.camera_entity;
    if (!world.camera_entity) {
        world.camera = view.camera;
    }
    bool const                          camera_cut = world.camera_entity != world_.camera_entity;
    std::unique_ptr<renderer::Renderer> replacement;
    if (!renderer_ || renderer_->descriptor_binding() != frame.descriptor_binding ||
        renderer_->ray_geometry_mode() != frame.ray_geometry_mode || renderer_->ray_build() != frame.ray_build) {
        replacement =
            std::make_unique<renderer::Renderer>(resources->device(), shaders, resources, frame.descriptor_binding,
                                                 renderer::RendererLifetime::WaitForIdle, frame.ray_geometry_mode, frame.ray_build);
    }
    publish(std::move(staged), std::move(world), frame, std::move(replacement));
    frame_ = frame;
    if (failed_ || camera_cut) {
        renderer_->reset_surface_history();
    }
    failed_ = false;
}

void LevelViewport::publish(ViewportScene staged, scene::RenderWorldSnapshot world, renderer::FrameOptions const& frame,
                            std::unique_ptr<renderer::Renderer> replacement) {
    TAJS_PROFILE_SCOPE_CATEGORY("Publish render world", diagnostics::Category::Scene);
    world.terrain_cell_proxies = terrain_proxies(frame);
    scene::stream_render_cells(world, world.camera.position);
    auto& renderer = replacement ? *replacement : *renderer_;
    renderer.set_interactive_world(world, frame);
    if (replacement) {
        renderer_ = std::move(replacement);
        extent_ = {};
        submission_ = 0;
    }
    world_ = std::move(world);
    drag_revision_ = 0;
    visibility_ = std::move(staged);
    dirty_ = true;
    animation_pending_ = false;
}

void LevelViewport::stage(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState const& view,
                          renderer::FrameOptions const& frame) {
    TAJS_PROFILE_SCOPE_CATEGORY("Stage render world", diagnostics::Category::Scene);
    auto staged = viewport_scene(document, view.hidden, view.preview_camera);
    auto world = extract_base_world(staged.document(document), database, view);
    if (!world.camera_entity) {
        world.camera = view.camera;
    }
    publish(std::move(staged), std::move(world), frame);
}

void LevelViewport::sync_sky_clock(scene::SceneDocument const& document, assets::AssetDatabase const& database) {
    auto const* environment = scene::authored_environment(document);
    auto const  clock = environment && scene::environment_sky(*environment, database) ? environment->sky_clock : std::nullopt;
    if (clock == authored_clock_ && document.active_environment == clock_entity_) {
        return;
    }
    clock_entity_ = document.active_environment;
    authored_clock_ = playback_clock_ = clock;
    if (playback_clock_ && playback_clock_->playing) {
        playback_clock_ = scene::advance_sky_clock(*playback_clock_, 0.0);
    }
    playback_minutes_ = 0.0;
    playback_sample_elapsed_ = 0.F;
}

scene::RenderWorldSnapshot LevelViewport::extract_base_world(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                                             SceneDocumentViewState const& view) {
    sync_sky_clock(document, database);
    auto const preview = document.has<scene::CameraComponent>(view.preview_camera) ? view.preview_camera : 0U;
    return scene::extract_render_world(document, database, &animation_, sky_bake_.get(), playback_clock_ ? &*playback_clock_ : nullptr,
                                       {.entity = preview, .clipping = view.camera_clipping});
}

scene::CelestialSky const* LevelViewport::displayed_sky_clock(scene::EntityId const entity) const {
    return entity == clock_entity_ && world_.environment.celestial ? &*world_.environment.celestial : nullptr;
}

bool LevelViewport::sky_clock_finished() const {
    auto const* displayed = displayed_sky_clock(clock_entity_);
    return authored_clock_ && authored_clock_->playing && playback_clock_ && !playback_clock_->playing && displayed &&
           displayed->date == playback_clock_->date && displayed->hours == playback_clock_->hours;
}

bool LevelViewport::sky_clock_playing() const { return playback_clock_ && playback_clock_->playing && world_.environment.celestial; }

std::optional<scene::SkyClock> LevelViewport::edit_preview_clock(scene::SceneDocument const& document) const {
    auto const* displayed = displayed_sky_clock(document.active_environment);
    auto const& environment = scene::scene_environment(document);
    if (!displayed || !environment.sky_clock || environment.sky_clock != authored_clock_ ||
        environment.texture != world_.environment.texture) {
        return std::nullopt;
    }
    auto clock = *environment.sky_clock;
    clock.date = displayed->date;
    clock.hours = displayed->hours;
    return clock;
}

void LevelViewport::begin_sky_preview() { sky_preview_bake_->seed_from(*sky_bake_); }

void LevelViewport::set_drag_world(scene::RenderWorldSnapshot const* preview, std::uint64_t revision) {
    if (!renderer_ || failed_ || drag_revision_ == revision) {
        return;
    }
    renderer_->set_interactive_world(preview ? *preview : world_, frame_);
    drag_revision_ = revision;
    dirty_ = true;
}

void LevelViewport::set_edit_preview(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                     std::unordered_set<scene::EntityId> const& hidden, std::uint64_t revision) {
    auto const  visibility = viewport_scene(document, hidden);
    auto const& visible = visibility.document(document);
    auto const  clock = edit_preview_clock(visible);
    auto        preview = scene::extract_render_world(visible, database, &animation_, nullptr, clock ? &*clock : nullptr, {.entity = 0U});
    preview.camera = world_.camera;
    preview.terrain_cell_proxies = terrain_proxies(frame_);
    scene::stream_render_cells(preview, preview.camera.position);
    set_drag_world(&preview, revision);
}

void LevelViewport::clear_edit_preview(std::uint64_t revision) {
    if (revision && drag_revision_ == revision) {
        set_drag_world(nullptr, 0);
    }
}

void LevelViewport::set_visibility(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                   SceneDocumentViewState& view, std::unordered_set<scene::EntityId> hidden) {
    auto staged = viewport_scene(document, hidden, view.preview_camera);
    auto world = extract_base_world(staged.document(document), database, view);
    if (!world.camera_entity) {
        world.camera = view.camera;
    }
    publish(std::move(staged), std::move(world), frame_);
    view.hidden = std::move(hidden);
    camera_moved();
}

void LevelViewport::set_camera(SceneDocumentViewState& view, scene::Camera next, bool camera_cut) {
    if (next.near_distance_m != view.camera.near_distance_m || world_.cell_source) {
        scene::RenderWorldSnapshot staged;
        staged.cell_source = world_.cell_source;
        staged.excluded_cells = world_.excluded_cells;
        staged.terrain_cell_proxies = world_.terrain_cell_proxies;
        staged.proxy_cells = world_.proxy_cells;
        bool const changed = scene::stream_render_cells(staged, next.position);
        if (changed || next.near_distance_m != view.camera.near_distance_m) {
            if (!changed) {
                staged = world_;
            } else {
                staged.camera_entity = world_.camera_entity;
                staged.environment = world_.environment;
                staged.bounds = world_.bounds;
            }
            staged.camera = next;
            renderer_->set_interactive_world(staged, frame_);
            world_ = std::move(staged);
            drag_revision_ = 0;
        }
    }
    view.camera = next;
    world_.camera = next;
    if (camera_cut) {
        renderer_->reset_surface_history();
    }
    camera_moved();
}

void LevelViewport::tick_animation(graphics::Device const& device, scene::SceneDocument const& document,
                                   assets::AssetDatabase const& database, SceneDocumentViewState const& view, float elapsed) {
    TAJS_PROFILE_SCOPE_CATEGORY("Viewport animation", diagnostics::Category::Scene);
    if (!renderer_ || failed_ || publication_pending_ || drag_revision_) {
        return;
    }
    animation_pending_ |= animation_.advance(elapsed);
    if (sky_clock_playing()) {
        playback_minutes_ += static_cast<double>(elapsed) * authored_clock_->minutes_per_second;
        playback_sample_elapsed_ += elapsed;
        constexpr float sample_period = 0.125F;
        if (playback_sample_elapsed_ >= sample_period) {
            playback_sample_elapsed_ = std::fmod(playback_sample_elapsed_, sample_period);
            auto const next = scene::advance_sky_clock(*authored_clock_, playback_minutes_);
            animation_pending_ |= playback_clock_ != next;
            playback_clock_ = next;
        }
    }
    animation_pending_ |= sky_bake_->ready();
    if (animation_pending_ && device.submission_complete(submission_)) {
        stage(document, database, view, frame_);
    }
}

void LevelViewport::animation_play(scene::EntityId player, bool playing) {
    animation_.play(player, playing);
    animation_pending_ = true;
}

void LevelViewport::animation_seek(scene::EntityId player, float seconds) {
    animation_.seek(player, seconds);
    animation_pending_ = true;
    if (renderer_) {
        renderer_->reset_surface_history();
    }
}

void LevelViewport::animation_clip(scene::EntityId player, std::uint32_t clip) {
    animation_.select_clip(player, clip);
    animation_pending_ = true;
    if (renderer_) {
        renderer_->reset_surface_history();
    }
}

void LevelViewport::set_output(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState& view,
                               renderer::Output output) {
    bool const reference_override = output == renderer::Output::PathReference ? !view.reference_override : false;
    auto const ordinary_output = output == renderer::Output::PathReference ? view.output : output;
    auto const selected_output = reference_override ? renderer::Output::PathReference : ordinary_output;
    if (frame_.output == selected_output) {
        return;
    }
    auto frame = frame_;
    frame.output = selected_output;
    if ((renderer::frame_needs_ray_scene(frame) && !renderer::frame_needs_ray_scene(frame_)) ||
        terrain_proxies(frame) != terrain_proxies(frame_)) {
        stage(document, database, view, frame);
    }
    frame_ = frame;
    view.output = ordinary_output;
    view.reference_override = reference_override;
    dirty_ = true;
}

ViewportWork LevelViewport::plan(graphics::Device const& device, SIZE viewport, bool moving) {
    if (!renderer_ || failed_ || viewport.cx <= 0 || viewport.cy <= 0) {
        return {};
    }
    if (moving || viewport.cx != extent_.cx || viewport.cy != extent_.cy) {
        dirty_ = true;
    }
    bool const     ready = renderer_->preview_texture().resource != nullptr;
    bool const     changed = dirty_;
    bool const     available = renderer_->frame_plan().available();
    bool const     path = renderer::frame_uses_path_transport(frame_);
    unsigned const limit = renderer::path_sample_limit(frame_);
    // Temporal history and probe convergence don't end interactive rendering.
    // Only a finite path budget can settle an available output.
    bool const live = available && (!path || renderer_->path_samples() < limit);
    bool const scene_pending = !ready || changed || live || renderer_->probes_pending() != 0U || renderer_->shadows_pending() != 0U ||
                               renderer_->ray_build_pending();
    // Playback and publication can wake a settled view before they produce a new scene.
    bool const live_updates =
        animation_.playing() || animation_pending_ || sky_bake_->pending() || sky_preview_bake_->pending() || sky_clock_playing();
    bool const can_record = device.submission_complete(submission_);
    auto       pipelines = renderer::PipelinePreparation{};
    if (can_record && scene_pending) {
        resize(viewport);
        pipelines = renderer_->poll_pipelines(world_.camera, frame_);
        if (pipelines.state != renderer::PipelinePreparation::State::Ready) {
            return {.pipelines = pipelines,
                    .pending = live_updates || pipelines.state == renderer::PipelinePreparation::State::Pending,
                    .live_updates = live_updates};
        }
    }
    return {.render = can_record && scene_pending,
            .refresh_overlay = overlay_dirty_ && ready && !changed && can_record,
            .waiting_for_submission = !can_record && (scene_pending || overlay_dirty_ || animation_pending_),
            .pipelines = pipelines,
            .pending = scene_pending || overlay_dirty_ || live_updates,
            .live_updates = live_updates};
}

void LevelViewport::resize(SIZE viewport) {
    TAJS_PROFILE_SCOPE_CATEGORY("Viewport resize", diagnostics::Category::Render);
    renderer_->resize(static_cast<unsigned>(viewport.cx), static_cast<unsigned>(viewport.cy));
    renderer_->prepare(world_.camera, frame_);
}

void LevelViewport::record(SIZE viewport, ViewportWork work, scene::Camera const& camera, scene::Bounds const* selection,
                           std::span<renderer::OverlayTriangle const> overlay) {
    TAJS_PROFILE_SCOPE_CATEGORY("Viewport record", diagnostics::Category::Render);
    if (work.render) {
        renderer_->record(camera, frame_, selection, overlay);
        extent_ = viewport;
        dirty_ = false;
    } else if (work.refresh_overlay) {
        renderer_->record_preview_overlay(selection, overlay);
    }
    overlay_dirty_ = false;
}

void LevelViewport::camera_moved() {
    renderer_->camera_moved();
    dirty_ = true;
}

std::vector<std::uint8_t> LevelViewport::capture(SIZE extent, scene::Camera const& camera) {
    resize(extent);
    auto capture = frame_;
    capture.ray_build.asynchronous = false;
    capture.material_mip_upload_kib = 0U;
    renderer_->draw(camera, capture);
    invalidate_overlay();
    return renderer_->capture();
}
} // namespace tajs::editor
