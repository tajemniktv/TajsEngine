#include "engine/core/diagnostics/diagnostics.h"

#include "editor/level_viewport.h"
#include "engine/scene/document_validation.h"
#include "engine/scene/document.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace tajs::editor {
using namespace DirectX;

namespace {
bool same_publication_inputs(scene::RenderWorldSnapshot const& world, renderer::FrameOptions const& frame,
                             renderer::FrameOptions const& previous) {
    auto const next = renderer::world_requirements(world, frame);
    auto const before = renderer::world_requirements(world, previous);
    return next.terrain_cell_proxies == before.terrain_cell_proxies && next.ray_scene == before.ray_scene &&
           (next.mip_upload_kib != 0U) == (before.mip_upload_kib != 0U);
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

bool LevelViewport::needs_new_view(renderer::FrameOptions const& frame) const {
    // Ray layout is fixed at creation. Defer replacing a raster-only view
    // until a consumer actually requests that layout, including Reference.
    return !renderer_ || (renderer::frame_needs_ray_scene(frame) &&
                          (renderer_->ray_geometry_mode != frame.ray_geometry_mode || renderer_->ray_build != frame.ray_build));
}

void LevelViewport::update_settings(scene::SceneDocument const& document, SceneDocumentViewState& view, renderer::FrameOptions frame,
                                    scene::CameraClipping clipping) {
    renderer::select_frame_output(frame, view.render_output());
    frame.debug_light = view.debug_light;
    bool const clip_changed =
        clipping.near_distance_m != view.camera_clipping.near_distance_m || clipping.far_distance_m != view.camera_clipping.far_distance_m;
    view.camera_clipping = clipping;
    if (publication_pending_)
        return;
    if (failed_ || needs_new_view(frame) || !same_publication_inputs(world_, frame, frame_) ||
        (clip_changed && view.preview_camera &&
         (!document.has<scene::CameraComponent>(view.preview_camera) ||
          document.get<scene::CameraComponent>(view.preview_camera).inherit_clipping))) {
        invalidate_publication();
        return;
    }
    // Keep scene identity, drag previews and camera motion intact. The renderer
    // checks effective lighting and path inputs on the next recorded frame.
    configuration_changed_ = true;
    frame_ = frame;
    dirty_ = true;
}

void LevelViewport::refresh(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState& view,
                            renderer::FrameOptions frame, std::filesystem::path const& shaders,
                            std::shared_ptr<renderer::RenderResources> const& resources) {
    TAJS_PROFILE_SCOPE_CATEGORY("Viewport publication", diagnostics::Category::Scene);
    publication_pending_ = false;
    renderer::select_frame_output(frame, view.render_output());
    frame.debug_light = view.debug_light;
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
    bool const                  camera_cut = world.camera_entity != world_.camera_entity;
    std::shared_ptr<RenderView> replacement;
    if (needs_new_view(frame))
        replacement = std::make_shared<RenderView>(frame, resources, shaders);
    // After losing a render view, an existing CPU simulation is still valid.
    bool const retain_simulation = !renderer_ && simulation_;
    publish(std::move(staged), std::move(world), frame, std::move(replacement), retain_simulation);
    configuration_changed_ = true;
    frame_ = frame;
    if (failed_ || camera_cut) {
        reset_ = true;
    }
    failed_ = false;
}

void LevelViewport::release_graphics() {
    renderer_.reset();
    publication_.reset();
    extent_ = {};
    failed_ = false;
    publication_pending_ = true;
    reset_ = true;
    overlay_dirty_ = true;
}

void LevelViewport::publish(ViewportScene staged, scene::RenderWorldSnapshot world, renderer::FrameOptions const& frame,
                            std::shared_ptr<RenderView> replacement, bool retain_simulation) {
    TAJS_PROFILE_SCOPE_CATEGORY("Publish render world", diagnostics::Category::Scene);
    world.terrain_cell_proxies = renderer::frame_publication(frame).terrain_cell_proxies;
    scene::stream_render_cells(world, world.camera.position);
    translating_ = 0;
    pose_publisher_ = {};
    publication_ = retain_simulation ? simulation_->world() : world;
    if (replacement) {
        renderer_ = std::move(replacement);
        extent_ = {};
    }
    if (!retain_simulation) {
        simulation_.reset();
    }
    world_ = std::move(world);
    drag_revision_ = 0;
    visibility_ = std::move(staged);
    dirty_ = true;
    animation_pending_ = false;
    sky_pending_ = false;
}

void LevelViewport::stage(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState const& view,
                          renderer::FrameOptions const& frame) {
    TAJS_PROFILE_SCOPE_CATEGORY("Stage render world", diagnostics::Category::Scene);
    auto staged = viewport_scene(document, view.hidden, view.preview_camera);
    auto world = extract_base_world(staged.document(document), database, view);
    if (!world.camera_entity) {
        world.camera = view.camera;
    }
    std::shared_ptr<RenderView> replacement;
    if (renderer_ && needs_new_view(frame))
        replacement = std::make_shared<RenderView>(frame, renderer_->resources, renderer_->shaders);
    publish(std::move(staged), std::move(world), frame, std::move(replacement));
}

bool LevelViewport::translate_gesture(scene::SceneDocument const& document, assets::AssetDatabase const& database, scene::EntityId entity) {
    // The first sample is staged normally and seeds the immutable base.
    // Later samples only touch the translated primitive. Composition, children
    // and animations can change other rows and require normal extraction.
    if (!entity || publication_pending_ || failed_ || simulation_ || drag_revision_ || !frame_.gpu_geometry ||
        renderer::frame_needs_ray_scene(frame_) || world_.cell_source || world_.particle_batch || world_.camera_entity)
        return false;
    if (!translating_) {
        if (world_.animation_layout || world_.sections.size() < 2)
            return false;
        auto const  record = document.record(entity);
        auto const& mesh = record.components.static_mesh;
        if (!mesh || record.parent || record.composition || mesh->anchor_height_m || mesh->terrain_region)
            return false;
        scene::EntityComponents only_mesh;
        only_mesh.static_mesh = mesh;
        if (!(record.components == only_mesh))
            return false;
        for (auto id : document.entities()) {
            auto const* parent = document.try_get<scene::ParentComponent>(id);
            if (parent && parent->entity == entity)
                return false;
        }
        auto const placement = scene::resolve_static_mesh_placement(record, database);
        if (placement.mesh.terrain)
            return false;
        cylindrical_.clear();
        scene::AnimationLayout layout;
        for (std::size_t i = 0; i < world_.sections.size(); ++i) {
            auto const& row = world_.sections[i];
            if (row.id != entity)
                continue;
            if (row.foliage_owner || row.terrain_lods || row.material.displacement_steps || !row.mesh)
                return false;
            auto const& primitives = placement.mesh.primitives;
            if (row.primitive >= primitives.size() || primitives[row.primitive].mesh != row.mesh)
                return false;
            cylindrical_.push_back(primitives[row.primitive].cylindrical_bounds);
            layout.dynamic_sections.push_back(i);
        }
        if (layout.dynamic_sections.empty() || layout.dynamic_sections.size() == world_.sections.size())
            return false;
        world_.animation_layout = std::make_shared<scene::AnimationLayout const>(std::move(layout));
        translating_ = entity;
    }
    if (translating_ != entity || !world_.animation_layout)
        return false;
    auto const& rows = world_.animation_layout->dynamic_sections;
    auto const  position = document.get<scene::TransformComponent>(entity).position;
    auto        transform = world_.sections.at(rows.front()).transform;
    transform._41 = position.x;
    transform._42 = position.y;
    transform._43 = position.z;
    // Validate all sections before changing any of them.
    std::vector<scene::Bounds> staged;
    staged.reserve(rows.size());
    for (auto index : rows) {
        auto const& row = world_.sections.at(index);
        auto const  bounds = scene::mesh_bounds(*row.mesh, XMLoadFloat4x4(&transform), cylindrical_.at(staged.size()));
        if (!XMVector3GreaterOrEqual(XMLoadFloat3(&bounds.min), XMLoadFloat3(&world_.bounds.min)) ||
            !XMVector3LessOrEqual(XMLoadFloat3(&bounds.max), XMLoadFloat3(&world_.bounds.max)))
            return false;
        staged.push_back(bounds);
    }
    for (std::size_t n = 0; n < rows.size(); ++n) {
        auto& row = world_.sections[rows[n]];
        row.transform = transform;
        row.bounds = staged[n];
    }
    publication_ = pose_publisher_.capture(world_);
    dirty_ = true;
    return true;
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
}

scene::RenderWorldSnapshot LevelViewport::extract_base_world(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                                             SceneDocumentViewState const& view) {
    sync_sky_clock(document, database);
    auto const preview = document.has<scene::CameraComponent>(view.preview_camera) ? view.preview_camera : 0U;
    return scene::extract_render_world(document, database, &animation_, playback_clock_ ? &*playback_clock_ : nullptr,
                                       {.entity = preview, .clipping = view.camera_clipping}, {}, {}, scene::ParticleExtraction::Sections,
                                       &animation_cache_);
}

scene::SkyClock const* LevelViewport::displayed_sky_clock(scene::EntityId const entity) const {
    return entity == clock_entity_ && world_.environment.celestial ? &world_.environment.celestial->clock : nullptr;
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

void LevelViewport::set_drag_world(scene::RenderWorldSnapshot const* preview, std::uint64_t revision) {
    if (!renderer_ || failed_ || drag_revision_ == revision) {
        return;
    }
    simulation_.reset();
    publication_ = scene::RenderWorldSnapshot(preview ? *preview : world_);
    drag_revision_ = revision;
    dirty_ = true;
}

void LevelViewport::set_edit_preview(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                     std::unordered_set<scene::EntityId> const& hidden, std::uint64_t revision) {
    auto const  visibility = viewport_scene(document, hidden);
    auto const& visible = visibility.document(document);
    auto const  clock = edit_preview_clock(visible);
    auto        preview = scene::extract_render_world(visible, database, &animation_, clock ? &*clock : nullptr, {.entity = 0U});
    preview.camera = world_.camera;
    preview.terrain_cell_proxies = renderer::frame_publication(frame_).terrain_cell_proxies;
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
    if (simulation_) {
        auto const revision = simulation_->scene_revision();
        simulation_->set_preview_camera(next);
        if (revision != simulation_->scene_revision() || next.near_distance_m != view.camera.near_distance_m)
            publication_ = simulation_->world();
        view.camera = next;
        reset_ |= camera_cut;
        camera_moved();
        return;
    }
    // World cells are selected by distance in the XZ plane.
    bool const moved_xz = next.position.x != world_.camera.position.x || next.position.z != world_.camera.position.z;
    if (next.near_distance_m != view.camera.near_distance_m || (world_.cell_source && moved_xz)) {
        scene::RenderWorldSnapshot staged;
        staged.cell_source = world_.cell_source;
        staged.environment = world_.environment;
        staged.excluded_cells = world_.excluded_cells;
        staged.terrain_cell_proxies = world_.terrain_cell_proxies;
        staged.proxy_cells = world_.proxy_cells;
        bool const changed = scene::stream_render_cells(staged, next.position);
        if (changed || next.near_distance_m != view.camera.near_distance_m) {
            if (!changed) {
                staged = world_;
            } else {
                staged.camera_entity = world_.camera_entity;
                staged.bounds = world_.bounds;
            }
            staged.camera = next;
            publication_ = scene::RenderWorldSnapshot(staged);
            world_ = std::move(staged);
            drag_revision_ = 0;
        }
    }
    view.camera = next;
    world_.camera = next;
    if (camera_cut) {
        reset_ = true;
    }
    camera_moved();
}

void LevelViewport::toggle_simulation(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                      SceneDocumentViewState const& view, scene::RenderExtraction extraction) {
    if (simulation_) {
        simulation_.reset();
        invalidate_publication();
    } else {
        if (!renderer_ || failed_ || drag_revision_ || publication_pending_)
            throw std::runtime_error("Wait for the Scene to finish loading or editing.");
        auto visible = viewport_scene(document, view.hidden, view.preview_camera);
        auto session = std::make_unique<runtime::PlaySession>(visible.document(document), database, extraction);
        session->set_preview_camera(view.camera);
        publication_ = session->world();
        simulation_ = std::move(session);
        simulation_elapsed_ = {};
    }
    dirty_ = reset_ = true;
}

void LevelViewport::tick_animation(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                   SceneDocumentViewState const& view, float elapsed) {
    TAJS_PROFILE_SCOPE_CATEGORY("Viewport animation", diagnostics::Category::Scene);
    if (!renderer_ || failed_ || publication_pending_ || drag_revision_) {
        return;
    }
    if (simulation_) {
        using namespace std::chrono;
        simulation_elapsed_ += duration_cast<nanoseconds>(duration<float>(elapsed));
        if (!publication_) {
            auto const revision = simulation_->scene_revision();
            simulation_->advance(std::exchange(simulation_elapsed_, nanoseconds{}));
            if (simulation_->scene_revision() != revision) {
                publication_ = simulation_->world();
                dirty_ = true;
            }
        }
        return;
    }
    animation_pending_ |= animation_.advance(elapsed);
    if (sky_clock_playing()) {
        playback_minutes_ += static_cast<double>(elapsed) * authored_clock_->minutes_per_second;
        auto const next = scene::advance_sky_clock(*authored_clock_, playback_minutes_);
        sky_pending_ |= playback_clock_ != next;
        playback_clock_ = next;
    }
    // Stage one immutable pose while the GPU consumes the previous submission.
    // Keep advancing the clocks on extra UI wakes, but do not rebuild that queued
    // pose. plan() still fences replacement of the render view's GPU resources.
    if (!publication_ && (animation_pending_ || sky_pending_)) {
        if (animation_pending_) {
            if (animation_cache_ && scene::update_animation_world(world_, *animation_cache_, database, animation_,
                                                                  playback_clock_ ? &*playback_clock_ : nullptr, view.camera_clipping)) {
                if (!world_.camera_entity)
                    world_.camera = view.camera;
                publication_ = frame_.gpu_geometry ? pose_publisher_.capture(world_) : renderer::InteractiveWorld(world_);
                dirty_ = true;
                ++cached_pose_updates_;
                animation_pending_ = sky_pending_ = false;
            } else {
                stage(document, database, view, frame_);
            }
        } else {
            // Advancing the clock changes the celestial lights without rebuilding geometry.
            scene::update_sky_clock(world_, *playback_clock_);
            publication_ = scene::RenderWorldSnapshot(world_);
            dirty_ = true;
            sky_pending_ = false;
        }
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
        reset_ = true;
    }
}

void LevelViewport::animation_clip(scene::EntityId player, std::uint32_t clip) {
    animation_.select_clip(player, clip);
    animation_pending_ = true;
    if (renderer_) {
        reset_ = true;
    }
}

void LevelViewport::set_output(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState& view,
                               renderer::Output output, unsigned light_slot) {
    bool const reference_override = output == renderer::Output::PathReference ? !view.reference_override : false;
    auto const ordinary_output = output == renderer::Output::PathReference ? view.output : output;
    auto const selected_output = reference_override ? renderer::Output::PathReference : ordinary_output;
    if (output == renderer::Output::PathReference)
        light_slot = view.debug_light;
    if (frame_.output == selected_output && frame_.debug_light == light_slot) {
        return;
    }
    auto frame = frame_;
    renderer::select_frame_output(frame, selected_output);
    frame.debug_light = light_slot;
    if (!same_publication_inputs(world_, frame, frame_)) {
        stage(document, database, view, frame);
    }
    configuration_changed_ = true;
    frame_ = frame;
    view.output = ordinary_output;
    view.debug_light = light_slot;
    view.reference_override = reference_override;
    dirty_ = true;
}

ViewportWork LevelViewport::plan(graphics::Device const& device, SIZE viewport, bool moving) {
    if (!renderer_ || failed_ || viewport.cx <= 0 || viewport.cy <= 0) {
        return {};
    }
    bool const resized = viewport.cx != extent_.cx || viewport.cy != extent_.cy;
    if (moving || resized) {
        dirty_ = true;
    }
    auto const* gpu = renderer_->renderer.get();
    bool const  ready = gpu && gpu->preview_texture().resource;
    bool const  changed = dirty_ || renderer_->retry_frame;
    bool const  live = gpu && gpu->frame_plan().available() &&
                       (!renderer::frame_uses_path_transport(frame_) || gpu->path_samples() < renderer::path_sample_limit(frame_));
    bool const  scene_pending =
        !ready || changed || live || gpu->probes_pending() != 0U || gpu->shadows_pending() != 0U || gpu->ray_build_pending();
    overlay_dirty_ |= renderer_->retry_overlay;
    // Playback and publication can wake a settled view before they produce a new scene.
    bool const live_updates = simulating() || animation_.playing() || animation_pending_ || sky_pending_ || sky_clock_playing();
    // Stable scene work is ordered on the direct queue. Frame-local uploads,
    // descriptors and queries are owned by the command slot. Drain only the
    // old view before changing its resources or publishing a pending pose.
    bool const                    changed_inputs = publication_ || retry_ || resized || configuration_changed_;
    bool const                    replacing = changed_inputs || renderer_->pending_world || animation_pending_ || sky_pending_ || reset_;
    bool const                    can_record = !replacing || device.submission_complete(renderer_->submission);
    renderer::PipelinePreparation pipelines{renderer_->pipelines, renderer_->detail};
    // Camera motion alone cannot fix a rejected publication or a missing
    // recording attachment. Retry when its inputs change or the user asks.
    if (pipelines.state == renderer::PipelinePreparation::State::Failed && !changed_inputs) {
        return {.pipelines = pipelines, .pending = live_updates, .live_updates = live_updates};
    }
    return {.render = can_record && scene_pending,
            .refresh_overlay = overlay_dirty_ && ready && !changed && can_record,
            .waiting_for_submission = !can_record && (scene_pending || overlay_dirty_ || animation_pending_ || sky_pending_),
            .pipelines = pipelines,
            .pending = scene_pending || overlay_dirty_ || live_updates,
            .live_updates = live_updates};
}

LevelViewport::Request LevelViewport::request(SIZE size, ViewportWork const& work, scene::Camera camera,
                                              std::optional<scene::Bounds> selection, std::span<renderer::OverlayTriangle const> overlay) {
    Request result;
    result.target = renderer_;
    result.frame = frame_;
    result.camera = camera;
    if (work.render || work.refresh_overlay) {
        result.selection = selection;
        result.overlay.assign(overlay.begin(), overlay.end());
        overlay_dirty_ = false;
    }
    if (work.render) {
        result.world = std::exchange(publication_, {});
        result.reset = std::exchange(reset_, false);
        result.moved = std::exchange(moved_, false);
        result.retry = std::exchange(retry_, false);
        extent_ = size;
        configuration_changed_ = false;
        dirty_ = false;
    }
    return result;
}

void LevelViewport::Request::prepare(SIZE size, ViewportWork& work, renderer::RenderDiagnosticContext context) {
    if (!target || (!work.render && !work.refresh_overlay))
        return;
    // Keep the latest request until publication succeeds, including when
    // allocation fails before the renderer can accept any of its inputs.
    if (world) {
        target->pending_world = std::exchange(world, {});
    }
    if (!target->renderer) {
        target->renderer =
            std::make_unique<renderer::Renderer>(target->resources->device(), target->shaders, target->resources,
                                                 renderer::RendererLifetime::SubmissionOwned, target->ray_geometry_mode, target->ray_build);
        target->renderer->set_viewport_focused(target->focused);
    }
    auto& gpu = *target->renderer;
    target->id = gpu.diagnostics_id();
    gpu.set_diagnostic_context(context);
    if (!work.render)
        return;
    target->retry_frame = true;
    if (retry)
        gpu.retry_pipelines();
    // Select pages for the real viewport on the first publication. A zero
    // extent disables streaming and cooks a temporary full set of CPU LODs.
    gpu.resize(static_cast<unsigned>(size.cx), static_cast<unsigned>(size.cy));
    if (target->pending_world) {
        auto candidate = *target->pending_world;
        candidate.set_camera(camera);
        gpu.publish_interactive(std::move(candidate), frame);
        target->pending_world.reset();
    }
    if (reset)
        gpu.reset_surface_history();
    if (moved)
        gpu.camera_moved();
    gpu.prepare(camera, frame);
    auto const status = gpu.poll_pipelines(camera, frame);
    target->pipelines = status.state;
    target->detail = status.detail;
    if (status.state != renderer::PipelinePreparation::State::Ready) {
        work.render = false;
        work.refresh_overlay = false;
    }
}

void LevelViewport::Request::record(ViewportWork const& work, std::function<void()> const& next_submission) const {
    TAJS_PROFILE_SCOPE_CATEGORY("Viewport record", diagnostics::Category::Render);
    if (work.render) {
        target->renderer->record_for_display(camera, frame, next_submission, selection ? &*selection : nullptr, overlay);
        target->retry_frame = false;
    } else if (work.refresh_overlay) {
        target->renderer->record_preview_overlay(selection ? &*selection : nullptr, overlay);
    }
    if (target)
        target->retry_overlay = false;
}

void LevelViewport::camera_moved() { moved_ = dirty_ = true; }

std::vector<std::uint8_t> LevelViewport::Request::capture(SIZE extent) {
    auto work = ViewportWork{.render = true, .pipelines = {}};
    prepare(extent, work, {});
    auto options = frame;
    options.ray_build.asynchronous = false;
    options.material_mip_upload_kib = 0U;
    target->renderer->draw(camera, options);
    return target->renderer->capture();
}
} // namespace tajs::editor
