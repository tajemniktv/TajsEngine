#include "engine/core/diagnostics/diagnostics.h"

#include "editor/scene_viewport.h"
#include "engine/graphics/diagnostics/options.h"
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

scene::Camera frame_scene_bounds(scene::Bounds const& bounds) {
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

bool SceneViewport::needs_new_view(renderer::FrameOptions const& frame) const {
    // Ray layout is fixed at creation. Defer replacing a raster-only view
    // until a consumer actually requests that layout, including Reference.
    return !renderer_ || (renderer::frame_needs_ray_scene(frame) &&
                          (renderer_->ray_geometry_mode != frame.ray_geometry_mode || renderer_->ray_build != frame.ray_build));
}

void SceneViewport::update_settings(scene::SceneDocument const& document, SceneDocumentViewState& view, renderer::FrameOptions frame,
                                    scene::CameraClipping clipping) {
    if (live()) {
        return;
    }
    renderer::select_frame_output(frame, view.render_output());
    frame.debug_light = view.debug_light;
    frame.normal_comparison = view.reference_override ? renderer::NormalComparison{} : view.normal_comparison;
    bool const clip_changed =
        clipping.near_distance_m != view.camera_clipping.near_distance_m || clipping.far_distance_m != view.camera_clipping.far_distance_m;
    view.camera_clipping = clipping;
    if (publication_pending_)
        return;
    if (failed() || needs_new_view(frame) || !same_publication_inputs(world_, frame, frame_) ||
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

void SceneViewport::refresh(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState& view,
                            renderer::FrameOptions frame, std::filesystem::path const& shaders,
                            std::shared_ptr<renderer::RenderResources> const& resources) {
    TAJS_PROFILE_SCOPE_CATEGORY("Viewport publication", diagnostics::Category::Scene);
    publication_pending_ = false;
    if (live()) {
        // A live view can lose its GPU resources while its isolated World keeps running.
        if (needs_new_view(this->frame())) {
            renderer_ = std::make_shared<RenderView>(this->frame(), resources, shaders);
        }
        if (simulation_) {
            publication_ = world();
        }
        dirty_ = configuration_changed_ = true;
        failure_ = PublicationFailure::None;
        return;
    }
    renderer::select_frame_output(frame, view.render_output());
    frame.debug_light = view.debug_light;
    frame.normal_comparison = view.reference_override ? renderer::NormalComparison{} : view.normal_comparison;
    auto staged = hidden_graph_entities(document, view.hidden);
    auto world = extract_base_world(document, database, view, view.hidden);
    if (!view.framed) {
        view.camera = frame_scene_bounds(world.bounds);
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
    publish(std::move(staged), std::move(world), frame, std::move(replacement));
    configuration_changed_ = true;
    frame_ = frame;
    if (failed() || camera_cut) {
        reset_ = true;
    }
    failure_ = PublicationFailure::None;
}

void SceneViewport::release_graphics() {
    renderer_.reset();
    publication_.reset();
    extent_ = {};
    failure_ = PublicationFailure::None;
    publication_pending_ = true;
    reset_ = true;
    overlay_dirty_ = true;
}

void SceneViewport::publish(std::vector<std::uint8_t> hidden, scene::RenderWorldSnapshot world, renderer::FrameOptions const& frame,
                            std::shared_ptr<RenderView> replacement) {
    TAJS_PROFILE_SCOPE_CATEGORY("Publish render world", diagnostics::Category::Scene);
    world.terrain_cell_proxies = renderer::frame_publication(frame).terrain_cell_proxies;
    scene::stream_render_cells(world, world.camera.position);
    translating_ = 0;
    pose_publisher_ = {};
    publication_ = world;
    if (replacement) {
        renderer_ = std::move(replacement);
        extent_ = {};
    }
    world_ = std::move(world);
    drag_revision_ = 0;
    hidden_ = std::move(hidden);
    outline_.update(this->world(), hidden_);
    dirty_ = true;
    reset_ |= extracted_.cut != preview_->revision().cut;
    extracted_ = preview_->revision();
}

void SceneViewport::stage(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState const& view,
                          renderer::FrameOptions const& frame) {
    TAJS_PROFILE_SCOPE_CATEGORY("Stage render world", diagnostics::Category::Scene);
    if (live()) {
        return;
    }
    auto staged = hidden_graph_entities(document, view.hidden);
    auto world = extract_base_world(document, database, view, view.hidden);
    if (!world.camera_entity) {
        world.camera = view.camera;
    }
    std::shared_ptr<RenderView> replacement;
    if (renderer_ && needs_new_view(frame))
        replacement = std::make_shared<RenderView>(frame, renderer_->resources, renderer_->shaders);
    publish(std::move(staged), std::move(world), frame, std::move(replacement));
}

bool SceneViewport::translate_gesture(scene::SceneDocument const& document, assets::AssetDatabase const& database, scene::EntityId entity) {
    // The first sample is staged normally and seeds the immutable base.
    // Later samples only touch the translated primitive. Composition, children
    // and animations can change other rows and require normal extraction.
    if (!entity || publication_pending_ || failed() || live() || drag_revision_ || !frame_.gpu_geometry ||
        renderer::frame_needs_ray_scene(frame_) || world_.cell_source || world_.particle_batch || world_.camera_entity) {
        return false;
    }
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

scene::RenderWorldSnapshot SceneViewport::extract_base_world(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                                             SceneDocumentViewState const&              view,
                                                             std::unordered_set<scene::EntityId> const& hidden) {
    preview_ = view.editor_world();
    preview_->synchronize(document, database);
    auto const                         camera = document.has<scene::CameraComponent>(view.preview_camera) ? view.preview_camera : 0U;
    std::vector<scene::EntityId> const excluded(hidden.begin(), hidden.end());
    return scene::extract_render_world(document, database, &preview_->animation_, preview_->clock(),
                                       {.entity = camera, .clipping = view.camera_clipping, .hidden = excluded}, preview_->particle_time(),
                                       {}, scene::ParticleExtraction::Sections, &animation_cache_);
}

scene::SkyClock const* SceneViewport::displayed_sky_clock(scene::EntityId const entity) const {
    return preview_ && entity == preview_->clock_entity_ && world_.environment.celestial ? &world_.environment.celestial->clock : nullptr;
}

bool SceneViewport::sky_clock_finished() const {
    return preview_ && preview_->sky_finished() && extracted_.sky == preview_->revision().sky;
}

scene::RenderWorldSnapshot SceneViewport::edit_preview(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                                       std::unordered_set<scene::EntityId> const& hidden) {
    auto const* displayed = displayed_sky_clock(document.active_environment);
    auto const& environment = scene::scene_environment(document);
    if (!displayed || !environment.sky_clock || environment.sky_clock != preview_->authored_clock_ ||
        environment.texture != world_.environment.texture) {
        displayed = nullptr;
    }
    std::vector<scene::EntityId> const excluded(hidden.begin(), hidden.end());
    return scene::extract_render_world(document, database, preview_ ? &preview_->animation_ : nullptr, displayed,
                                       {.entity = 0U, .hidden = excluded},
                                       preview_ ? preview_->particle_time() : std::chrono::nanoseconds{});
}

void SceneViewport::set_drag_world(scene::RenderWorldSnapshot const* preview, std::uint64_t revision) {
    if (!renderer_ || failed() || live() || drag_revision_ == revision) {
        return;
    }
    publication_ = scene::RenderWorldSnapshot(preview ? *preview : world_);
    drag_revision_ = revision;
    dirty_ = true;
}

void SceneViewport::set_edit_preview(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                     std::unordered_set<scene::EntityId> const& hidden, std::uint64_t revision) {
    auto preview = edit_preview(document, database, hidden);
    preview.camera = world_.camera;
    preview.terrain_cell_proxies = renderer::frame_publication(frame_).terrain_cell_proxies;
    scene::stream_render_cells(preview, preview.camera.position);
    set_drag_world(&preview, revision);
}

void SceneViewport::clear_edit_preview(std::uint64_t revision) {
    if (revision && drag_revision_ == revision) {
        set_drag_world(nullptr, 0);
    }
}

void SceneViewport::set_visibility(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                   SceneDocumentViewState& view, std::unordered_set<scene::EntityId> hidden) {
    // The visibility filter is part of the isolated session's launch snapshot.
    if (live()) {
        throw std::invalid_argument("Stop playback before changing viewport visibility.");
    }
    auto staged = hidden_graph_entities(document, hidden);
    auto world = extract_base_world(document, database, view, hidden);
    if (!world.camera_entity) {
        world.camera = view.camera;
    }
    publish(std::move(staged), std::move(world), frame_);
    view.hidden = std::move(hidden);
    camera_moved();
}

void SceneViewport::set_outline(SelectionOutline outline) {
    outline_ = std::move(outline);
    outline_.update(world(), hidden_);
    invalidate_overlay();
}

void SceneViewport::set_camera(SceneDocumentViewState& view, scene::Camera next, bool camera_cut) {
    if (play_) {
        return;
    }
    if (simulation_) {
        auto&      session = simulation_->session_;
        auto const revision = session.scene_revision();
        session.set_preview_camera(next);
        if (revision != session.scene_revision() || next.near_distance_m != view.camera.near_distance_m) {
            publication_ = session.world();
            outline_.update(session.world(), hidden_);
        }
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
            outline_.update(world_, hidden_);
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

void SceneViewport::start_play(runtime::PlayPreview preview, scene::Camera const& observer) {
    if (live() || !renderer_ || failed() || drag_revision_ || publication_pending_) {
        throw std::runtime_error("Finish editing or stop the running session before starting Play.");
    }
    auto play = std::make_shared<application::PlayRuntime>(std::move(preview), observer);
    auto renderer = std::make_shared<RenderView>(play->options(), renderer_->resources, renderer_->shaders);
    play_ = std::move(play);
    renderer_ = std::move(renderer);
    play_version_ = {};
    extent_ = {};
    publication_.reset();
    overlay_dirty_ = moved_ = reset_ = false;
    dirty_ = configuration_changed_ = true;
}

bool SceneViewport::poll_play(SIZE extent, float dpi) {
    if (!play_ || !play_->poll(static_cast<unsigned>(std::max(0L, extent.cx)), static_cast<unsigned>(std::max(0L, extent.cy)), dpi)) {
        return false;
    }
    auto const& frame = *play_->latest();
    auto const  version = frame.observation.version;
    if (version.epoch != play_version_.epoch || version.scene != play_version_.scene) {
        world_ = frame.observation.snapshot();
        configuration_changed_ = dirty_ = true;
    } else if (version.motion != play_version_.motion) {
        world_.camera = frame.observation.camera;
        world_.camera_entity = frame.observation.camera_id();
        dirty_ = true;
    }
    play_version_ = version;
    return true;
}

void SceneViewport::stop_play() {
    if (!play_) {
        return;
    }
    play_.reset();
    release_graphics();
    world_ = {};
}

void SceneViewport::toggle_simulation(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                      SceneDocumentViewState& view, scene::RenderExtraction extraction) {
    if (simulation_) {
        view.camera = saved_camera_;
        view.bookmark = saved_bookmark_;
        view.preview_camera = saved_preview_;
        simulation_.reset();
        invalidate_publication();
    } else {
        if (play_ || !renderer_ || failed() || drag_revision_ || publication_pending_) {
            throw std::runtime_error("Wait for the Scene to finish loading or editing.");
        }
        auto visible = viewport_scene(document, view.hidden, 0);
        auto simulation = std::make_shared<SceneSimulation>(visible.document(document), database, extraction, view.document->primary());
        simulation->session_.set_preview_camera(view.camera);
        publication_ = simulation->session().world();
        saved_camera_ = view.camera;
        saved_bookmark_ = view.bookmark;
        saved_preview_ = std::exchange(view.preview_camera, 0);
        simulation_ = std::move(simulation);
        // viewport_scene already removed hidden entities. Its rows no longer
        // match the Edit mask, which refresh rebuilds from view.hidden at Stop.
        hidden_.clear();
        outline_ = {};
        simulation_elapsed_ = {};
    }
    dirty_ = reset_ = true;
}

void SceneViewport::tick_preview(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                 SceneDocumentViewState const& view, std::uint64_t update, float elapsed) {
    TAJS_PROFILE_SCOPE_CATEGORY("Viewport animation", diagnostics::Category::Scene);
    if (play_ || !renderer_ || failed() || publication_pending_ || drag_revision_) {
        return;
    }
    if (simulation_) {
        using namespace std::chrono;
        auto& session = simulation_->session_;
        if (std::exchange(simulation_->selection_changed_, false)) {
            auto const& level = session.level();
            auto const  index = level.index(simulation_->selected());
            set_outline(index && !is_hidden(*index) ? SelectionOutline(level, scene::EntityTransforms(level), *index) : SelectionOutline{});
        }
        simulation_elapsed_ += duration_cast<nanoseconds>(duration<float>(elapsed));
        if (!publication_) {
            auto const revision = session.scene_revision();
            session.advance(std::exchange(simulation_elapsed_, nanoseconds{}));
            if (session.scene_revision() != revision) {
                publication_ = session.world();
                outline_.update(session.world(), hidden_);
                dirty_ = true;
            }
        }
        return;
    }
    preview_->advance(update, elapsed);
    // Stage one immutable pose while the GPU consumes the previous submission.
    // Keep advancing the clocks on extra UI wakes, but do not rebuild that queued
    // pose. plan() still fences replacement of the render view's GPU resources.
    if (publication_ || !preview_pending()) {
        return;
    }
    auto const next = preview_->revision();
    if (next.particles != extracted_.particles) {
        stage(document, database, view, frame_);
        return;
    }
    if (next.pose != extracted_.pose) {
        if (!animation_cache_ || !scene::update_animation_world(world_, *animation_cache_, database, preview_->animation_,
                                                                preview_->clock(), view.camera_clipping)) {
            stage(document, database, view, frame_);
            return;
        }
        if (!world_.camera_entity) {
            world_.camera = view.camera;
        }
        publication_ = frame_.gpu_geometry ? pose_publisher_.capture(world_) : renderer::InteractiveWorld(world_);
        outline_.update(world_, hidden_);
        ++cached_pose_updates_;
        dirty_ = true;
    } else if (preview_->clock() && world_.environment.celestial) {
        // A sky-only step keeps geometry and each view's animation cache intact.
        scene::update_sky_clock(world_, *preview_->clock());
        publication_ = scene::RenderWorldSnapshot(world_);
        dirty_ = true;
    }
    reset_ |= extracted_.cut != next.cut;
    extracted_ = next;
}

void SceneViewport::set_output(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState& view,
                               renderer::Output output, unsigned light_slot, renderer::NormalComparison normal_comparison) {
    bool const reference_override = output == renderer::Output::PathReference ? !view.reference_override : false;
    auto const ordinary_output = output == renderer::Output::PathReference ? view.output : output;
    auto const selected_output = reference_override ? renderer::Output::PathReference : ordinary_output;
    if (output == renderer::Output::PathReference) {
        light_slot = view.debug_light;
        normal_comparison = view.normal_comparison;
    }
    auto const selected_comparison = reference_override ? renderer::NormalComparison{} : normal_comparison;
    if (frame_.output == selected_output && frame_.debug_light == light_slot && frame_.normal_comparison == selected_comparison) {
        return;
    }
    auto frame = frame_;
    renderer::select_frame_output(frame, selected_output);
    frame.debug_light = light_slot;
    frame.normal_comparison = selected_comparison;
    if (!same_publication_inputs(world_, frame, frame_)) {
        if (live()) {
            throw std::invalid_argument("Stop playback before changing the render path.");
        }
        stage(document, database, view, frame);
    }
    configuration_changed_ = true;
    frame_ = frame;
    view.output = ordinary_output;
    view.debug_light = light_slot;
    view.normal_comparison = normal_comparison;
    view.reference_override = reference_override;
    dirty_ = true;
}

void SceneViewport::RenderView::set_pipeline_status(renderer::PipelinePreparation status) {
    pipelines = status.state;
    detail = status.detail;
    // A failed view can still be composited, but it cannot spend a freed
    // allocation until an input change or Retry wakes it again.
    if (renderer && pipelines == renderer::PipelinePreparation::State::Failed) {
        renderer->withdraw_residency_demand();
    }
}

ViewportWork SceneViewport::plan(graphics::Device const& device, SIZE viewport, bool moving) {
    // Extraction can fail on the UI thread during recording. Wait for
    // planning between batches before touching the retained renderer.
    if (failure_ == PublicationFailure::PendingWithdrawal) {
        if (renderer_ && renderer_->renderer) {
            renderer_->renderer->withdraw_residency_demand();
        }
        failure_ = PublicationFailure::Withdrawn;
    }
    if (!renderer_ || failed() || viewport.cx <= 0 || viewport.cy <= 0) {
        return {};
    }
    if (play_ && !play_->latest()) {
        return {.pipelines = {}, .pending = true, .live_updates = true};
    }
    bool const resized = viewport.cx != extent_.cx || viewport.cy != extent_.cy;
    if (moving || resized) {
        dirty_ = true;
    }
    auto const* gpu = renderer_->renderer.get();
    bool const  ready = gpu && gpu->preview_texture().resource;
    bool const  changed = dirty_ || renderer_->retry_frame;
    bool const  live = gpu && gpu->frame_plan().available() &&
                       (!renderer::frame_uses_path_transport(frame()) || gpu->path_samples() < renderer::path_sample_limit(frame()));
    bool const  scene_pending =
        !ready || changed || live || gpu->probes_pending() != 0U || gpu->shadows_pending() != 0U || gpu->ray_build_pending();
    overlay_dirty_ |= renderer_->retry_overlay;
    // Playback and publication can wake a settled view before they produce a new scene.
    bool const live_updates = this->live() || preview_pending() || (preview_ && preview_->playing());
    // Stable scene work is ordered on the direct queue. Frame-local uploads,
    // descriptors and queries are owned by the command slot. Drain only the
    // old view before changing its resources or publishing a pending pose.
    bool const                    changed_inputs = publication_ || retry_ || resized || configuration_changed_;
    bool const                    replacing = changed_inputs || renderer_->pending_world || preview_pending() || reset_;
    bool const                    can_record = !replacing || device.submission_complete(renderer_->submission);
    renderer::PipelinePreparation pipelines{renderer_->pipelines, renderer_->detail};
    // Camera motion alone cannot fix a rejected publication or a missing
    // recording attachment. Retry when its inputs change or the user asks.
    if (pipelines.state == renderer::PipelinePreparation::State::Failed && !changed_inputs) {
        return {.pipelines = pipelines, .pending = live_updates, .live_updates = live_updates};
    }
    return {.render = can_record && scene_pending,
            .refresh_overlay = overlay_dirty_ && ready && !changed && can_record,
            .waiting_for_submission = !can_record && (scene_pending || overlay_dirty_ || preview_pending()),
            .pipelines = pipelines,
            .pending = scene_pending || overlay_dirty_ || live_updates,
            .live_updates = live_updates};
}

SceneViewport::Request SceneViewport::request(SIZE size, ViewportWork const& work, scene::Camera camera,
                                              std::optional<scene::Bounds> selection, std::span<renderer::OverlayTriangle const> overlay) {
    Request result;
    result.target = renderer_;
    result.frame = frame();
    if (play_ && work.render) {
        result.play = play_->latest();
    }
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

void SceneViewport::Request::prepare(SIZE size, ViewportWork& work, renderer::RenderDiagnosticContext context) {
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
    if (play) {
        auto const version = play->observation.version;
        context.update_id = play->update;
        context.camera_revision = version.motion;
        context.publication = {version.epoch, context.view_id, version.sequence, play->publication_id};
    }
    gpu.set_diagnostic_context(context);
    if (!work.render)
        return;
    target->retry_frame = true;
    if (retry)
        gpu.retry_pipelines();
    // Select pages for the real viewport on the first publication. A zero
    // extent disables streaming and cooks a temporary full set of CPU LODs.
    gpu.resize(static_cast<unsigned>(size.cx), static_cast<unsigned>(size.cy));
    if (play && !play->view->apply(gpu, play->observation, frame)) {
        work.render = work.refresh_overlay = false;
        return;
    }
    bool const publishing = play || target->pending_world;
    if (target->pending_world) {
        auto candidate = *target->pending_world;
        candidate.set_camera(camera);
        gpu.publish_interactive(std::move(candidate), frame);
        target->pending_world.reset();
    }
    if (publishing) {
        target->displacement.store(gpu.displacement_products());
    }
    if (reset)
        gpu.reset_surface_history();
    if (moved)
        gpu.camera_moved();
    gpu.prepare(camera, frame);
    if (auto request = pick.lock(); request && !request->frame_id && renderer::frame_uses_path_transport(frame) &&
                                    !graphics::graphics_diagnostics_options().ray_counters) {
        auto const& grid = gpu.upscaling_status();
        auto pixel = [](float uv, unsigned size) { return std::min(static_cast<unsigned>(std::clamp(uv, 0.F, 1.F) * size), size - 1U); };
        frame.path_pixel = std::array{pixel(request->u, grid.render_width), pixel(request->v, grid.render_height)};
        frame.path_restart_at_target = true;
    }
    auto const status = gpu.poll_pipelines(camera, frame);
    target->set_pipeline_status(status);
    if (status.state != renderer::PipelinePreparation::State::Ready) {
        work.render = false;
        work.refresh_overlay = false;
    }
}

void SceneViewport::Request::record(ViewportWork const& work) const {
    TAJS_PROFILE_SCOPE_CATEGORY("Viewport record", diagnostics::Category::Render);
    if (work.render) {
        target->renderer->record(camera, frame, selection ? &*selection : nullptr, overlay);
        if (auto request = pick.lock(); request && frame.path_pixel)
            request->frame_id = target->renderer->last_recorded_frame_id();
        target->retry_frame = false;
    } else if (work.refresh_overlay) {
        target->renderer->record_preview_overlay(selection ? &*selection : nullptr, overlay);
    }
    if (target)
        target->retry_overlay = false;
}

void SceneViewport::camera_moved() { moved_ = dirty_ = true; }

std::vector<std::uint8_t> SceneViewport::Request::capture(SIZE extent) {
    auto work = ViewportWork{.render = true, .pipelines = {}};
    prepare(extent, work, {});
    auto options = frame;
    options.ray_build.asynchronous = false;
    options.material_mip_upload_kib = 0U;
    target->renderer->draw(camera, options);
    return target->renderer->capture();
}
} // namespace tajs::editor
