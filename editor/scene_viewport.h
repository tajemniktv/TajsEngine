#pragma once

#include "editor/document_views.h"
#include "editor/scene_tools.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/scene/animation.h"
#include "engine/runtime/play_session.h"
#include "application/play_runtime.h"

#include <atomic>

namespace tajs::editor {
struct ViewportWork {
    bool                          render = false;
    bool                          refresh_overlay = false;
    bool                          waiting_for_submission = false;
    renderer::PipelinePreparation pipelines;
    // Keep the event loop awake for detached views with pending work.
    bool pending = false;
    bool live_updates = false;
};

scene::Camera frame_scene_bounds(scene::Bounds const& bounds);

// Simulate runs on the editor thread. Panels can inspect its World and
// change its local selection, but only the viewport advances the session.
class SceneSimulation {
public:
    SceneSimulation(scene::SceneDocument const& document, assets::AssetDatabase const& database, scene::RenderExtraction extraction,
                    scene::EntityId selected)
        : session_(document, database, extraction, runtime::SessionMode::Simulate), selected_(selected) {}

    [[nodiscard]] runtime::PlaySession const& session() const { return session_; }
    [[nodiscard]] scene::EntityId selected() const { return selected_; }
    void inspect(scene::EntityId id) {
        if (selected_ != id) {
            selected_ = id;
            selection_changed_ = true;
        }
    }

private:
    friend class SceneViewport;
    runtime::PlaySession session_;
    scene::EntityId      selected_;
    bool                 selection_changed_ = true;
};

// One render view follows its document view across hosts. A view owns its
// presentation and pose cache. Editor World playback belongs to the document.
class SceneViewport {
public:
    void refresh(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState& view,
                 renderer::FrameOptions frame, std::filesystem::path const& shaders,
                 std::shared_ptr<renderer::RenderResources> const& resources);
    void update_settings(scene::SceneDocument const& document, SceneDocumentViewState& view, renderer::FrameOptions frame,
                         scene::CameraClipping clipping);
    void stage(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState const& view,
               renderer::FrameOptions const& frame);
    // Only during an uninterrupted translation gesture. Stage again on false.
    bool translate_gesture(scene::SceneDocument const& document, assets::AssetDatabase const& database, scene::EntityId entity);
    void set_drag_world(scene::RenderWorldSnapshot const* preview, std::uint64_t revision);
    void set_edit_preview(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                          std::unordered_set<scene::EntityId> const& hidden, std::uint64_t revision);
    void clear_edit_preview(std::uint64_t revision);
    void set_visibility(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState& view,
                        std::unordered_set<scene::EntityId> hidden);
    void set_camera(SceneDocumentViewState& view, scene::Camera next, bool camera_cut = true);
    void set_output(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState& view,
                    renderer::Output output, unsigned light_slot = 0, renderer::NormalComparison normal_comparison = {});
    void tick_preview(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState const& view,
                      std::uint64_t update, float elapsed);
    void toggle_simulation(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState& view,
                           scene::RenderExtraction extraction);
    [[nodiscard]] bool simulating() const { return simulation_ != nullptr; }
    [[nodiscard]] bool playing() const { return play_ != nullptr; }
    [[nodiscard]] bool live() const { return playing() || simulating(); }
    [[nodiscard]] scene::Camera const& editing_camera(SceneDocumentViewState const& view) const {
        return simulation_ ? saved_camera_ : view.camera;
    }
    [[nodiscard]] std::shared_ptr<application::PlayRuntime> const& play() const { return play_; }
    [[nodiscard]] std::shared_ptr<SceneSimulation> const& simulation() const { return simulation_; }
    void start_play(runtime::PlayPreview preview, scene::Camera const& observer);
    bool poll_play(SIZE extent, float dpi);
    void stop_play();
    [[nodiscard]] std::uint64_t cached_pose_updates() const {
        return simulation_ ? simulation_->session().cached_pose_updates() : cached_pose_updates_;
    }
    [[nodiscard]] std::vector<scene::AnimationPlayback> animation_playback() const {
        if (play_) {
            return play_->latest() ? play_->latest()->animation : std::vector<scene::AnimationPlayback>{};
        }
        if (simulation_) {
            return simulation_->session().animation_playback();
        }
        return preview_ ? preview_->playback() : std::vector<scene::AnimationPlayback>{};
    }
    [[nodiscard]] scene::SkyClock const* displayed_sky_clock(scene::EntityId entity) const;
    [[nodiscard]] bool sky_clock_finished() const;
    [[nodiscard]] scene::RenderWorldSnapshot edit_preview(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                                          std::unordered_set<scene::EntityId> const& hidden);

    void invalidate_publication() {
        if (live()) {
            return;
        }
        translating_ = 0;
        publication_pending_ = true;
    }
    // At an idle recording boundary, drop the device view and request republication.
    void release_graphics();
    [[nodiscard]] bool publication_pending() const { return publication_pending_; }
    void publication_failed() {
        if (!failed()) {
            failure_ = PublicationFailure::PendingWithdrawal;
        }
    }
    [[nodiscard]] bool failed() const { return failure_ != PublicationFailure::None; }
    [[nodiscard]] bool available() const { return renderer_ != nullptr; }
    [[nodiscard]] renderer::FrameOptions const& frame() const { return play_ ? play_->options() : frame_; }
    [[nodiscard]] scene::RenderWorldSnapshot const& world() const { return simulation_ ? simulation_->session().world() : world_; }
    [[nodiscard]] PickWorld pick_world() const { return {world(), renderer_ ? renderer_->displacement.load() : nullptr}; }
    [[nodiscard]] scene::Camera const& display_camera(SceneDocumentViewState const& view) const {
        if (play_ && play_->latest()) {
            return play_->latest()->observation.camera;
        }
        return world().camera_entity ? world().camera : view.camera;
    }
    [[nodiscard]] std::span<std::uint8_t const> hidden() const { return hidden_; }
    [[nodiscard]] bool is_hidden(std::size_t index) const { return index < hidden_.size() && hidden_[index]; }
    void set_outline(SelectionOutline outline);
    [[nodiscard]] std::optional<scene::Bounds> const& selection_bounds() const { return outline_.bounds(); }

    // Only the recording owner touches GPU state during a batch. The UI
    // consumes feedback between batches and can replace the handle at any time.
    struct RenderView {
        RenderView(renderer::FrameOptions const& frame, std::shared_ptr<renderer::RenderResources> const& shared_resources,
                   std::filesystem::path const& shader_assets)
            : ray_geometry_mode(frame.ray_geometry_mode), ray_build(frame.ray_build), resources(shared_resources), shaders(shader_assets) {}
        void set_pipeline_status(renderer::PipelinePreparation status);
        scene::RayGeometryMode const                           ray_geometry_mode;
        scene::RayBuildSettings const                          ray_build;
        std::shared_ptr<renderer::RenderResources>             resources;
        std::filesystem::path                                  shaders;
        std::unique_ptr<renderer::Renderer>                    renderer;
        std::optional<renderer::InteractiveWorld>              pending_world;
        std::atomic<std::uint64_t>                             id{0};
        std::atomic<renderer::MeshDisplacementCache::Snapshot> displacement;
        std::uint64_t                                          submission = 0;
        renderer::PipelinePreparation::State                   pipelines{};
        std::string                                            detail;
        bool                                                   focused = false;
        bool                                                   retry_frame = false;
        bool                                                   retry_overlay = false;
    };
    struct Request {
        std::shared_ptr<RenderView>                   target;
        std::shared_ptr<application::PlayFrame const> play;
        std::optional<renderer::InteractiveWorld>     world;
        renderer::FrameOptions                        frame;
        std::weak_ptr<PathPick>                       pick;
        scene::Camera                                 camera;
        std::optional<scene::Bounds>                  selection;
        std::vector<renderer::OverlayTriangle>        overlay;
        bool                                          reset = false, moved = false, retry = false;
        void prepare(SIZE size, ViewportWork& work, renderer::RenderDiagnosticContext context);
        void record(ViewportWork const& work) const;
        [[nodiscard]] std::vector<std::uint8_t> capture(SIZE extent);
    };
    Request request(SIZE size, ViewportWork const& work, scene::Camera camera, std::optional<scene::Bounds> selection,
                    std::span<renderer::OverlayTriangle const> overlay);
    [[nodiscard]] auto const& render_view() const { return renderer_; }
    [[nodiscard]] unsigned path_samples() const { return renderer_ && renderer_->renderer ? renderer_->renderer->path_samples() : 0U; }
    [[nodiscard]] unsigned probes_pending() const { return renderer_ && renderer_->renderer ? renderer_->renderer->probes_pending() : 0U; }
    [[nodiscard]] bool temporal_pending() const { return renderer_ && renderer_->renderer && renderer_->renderer->temporal_pending(); }
    [[nodiscard]] ViewportWork plan(graphics::Device const& device, SIZE viewport, bool moving);
    [[nodiscard]] std::uint64_t diagnostics_id() const { return renderer_ ? renderer_->id.load() : 0; }
    void request_sample() { dirty_ = configuration_changed_ = true; }
    void invalidate_overlay() { overlay_dirty_ = true; }
    void retry_pipelines() { retry_ = dirty_ = true; }
    void camera_moved();

private:
    [[nodiscard]] bool needs_new_view(renderer::FrameOptions const& frame) const;
    void publish(std::vector<std::uint8_t> hidden, scene::RenderWorldSnapshot world, renderer::FrameOptions const& frame,
                 std::shared_ptr<RenderView> replacement = {});
    [[nodiscard]] bool preview_pending() const { return !live() && preview_ && extracted_ != preview_->revision(); }
    scene::RenderWorldSnapshot extract_base_world(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                                  SceneDocumentViewState const& view, std::unordered_set<scene::EntityId> const& hidden);

    std::shared_ptr<RenderView>                 renderer_;
    std::optional<renderer::InteractiveWorld>   publication_;
    bool                                        reset_ = false, moved_ = false, retry_ = false;
    std::vector<std::uint8_t>                   hidden_;
    SelectionOutline                            outline_;
    renderer::PosePublisher                     pose_publisher_;
    scene::EntityId                             translating_ = 0;
    std::vector<bool>                           cylindrical_;
    scene::RenderWorldSnapshot                  world_;
    renderer::FrameOptions                      frame_;
    std::shared_ptr<EditorWorld>                preview_;
    EditorWorld::Revision                       extracted_;
    std::shared_ptr<SceneSimulation>            simulation_;
    scene::Camera                               saved_camera_, saved_bookmark_;
    scene::EntityId                             saved_preview_ = 0;
    std::shared_ptr<application::PlayRuntime>   play_;
    runtime::PlayVersion                        play_version_;
    std::chrono::nanoseconds                    simulation_elapsed_{};
    std::shared_ptr<scene::AnimationExtraction> animation_cache_;
    std::uint64_t                               cached_pose_updates_ = 0;
    bool                                        configuration_changed_ = true;
    bool                                        dirty_ = true;
    SIZE                                        extent_{};

    std::uint64_t drag_revision_ = 0;
    bool          overlay_dirty_ = true;
    enum class PublicationFailure { None, PendingWithdrawal, Withdrawn };
    PublicationFailure failure_ = PublicationFailure::None;
    bool               publication_pending_ = true;
};
} // namespace tajs::editor
