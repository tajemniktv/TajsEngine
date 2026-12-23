#pragma once

#include "editor/document_views.h"
#include "editor/scene_tools.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/scene/animation.h"
#include "engine/runtime/play_session.h"

#include <atomic>
#include <functional>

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

scene::Camera frame_level_bounds(scene::Bounds const& bounds);

// One render view follows the document view across window hosts. Camera and selection
// remain in the document view. Accepted authoring data is an input to publication.
class LevelViewport {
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
                    renderer::Output output, unsigned light_slot = 0);
    void tick_animation(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState const& view,
                        float elapsed);
    void toggle_simulation(scene::SceneDocument const& document, assets::AssetDatabase const& database, SceneDocumentViewState const& view,
                           scene::RenderExtraction extraction);
    [[nodiscard]] bool simulating() const { return simulation_ != nullptr; }
    void animation_play(scene::EntityId player, bool playing);
    void animation_seek(scene::EntityId player, float seconds);
    void animation_clip(scene::EntityId player, std::uint32_t clip);
    [[nodiscard]] std::uint64_t cached_pose_updates() const {
        return simulation_ ? simulation_->cached_pose_updates() : cached_pose_updates_;
    }
    [[nodiscard]] std::vector<scene::AnimationPlayback> animation_playback() const {
        return simulation_ ? simulation_->animation_playback() : animation_.playback();
    }
    [[nodiscard]] scene::SkyClock const* displayed_sky_clock(scene::EntityId entity) const;
    [[nodiscard]] bool sky_clock_finished() const;
    [[nodiscard]] std::optional<scene::SkyClock> edit_preview_clock(scene::SceneDocument const& document) const;

    void invalidate_publication() {
        simulation_.reset();
        translating_ = 0;
        publication_pending_ = true;
    }
    // At an idle recording boundary, drop the device view and request republication.
    void release_graphics();
    [[nodiscard]] bool publication_pending() const { return publication_pending_; }
    void publication_failed() { failed_ = true; }
    [[nodiscard]] bool failed() const { return failed_; }
    [[nodiscard]] bool available() const { return renderer_ != nullptr; }
    [[nodiscard]] renderer::FrameOptions const& frame() const { return frame_; }
    [[nodiscard]] scene::RenderWorldSnapshot const& world() const { return simulation_ ? simulation_->world() : world_; }
    [[nodiscard]] scene::Camera const& display_camera(SceneDocumentViewState const& view) const {
        return world().camera_entity ? world().camera : view.camera;
    }
    [[nodiscard]] ViewportScene const& visibility() const { return visibility_; }

    // Only the recording owner touches GPU state during a batch. The UI
    // consumes feedback between batches and can replace the handle at any time.
    struct RenderView {
        RenderView(renderer::FrameOptions const& frame, std::shared_ptr<renderer::RenderResources> const& shared_resources,
                   std::filesystem::path const& shader_assets)
            : ray_geometry_mode(frame.ray_geometry_mode), ray_build(frame.ray_build), resources(shared_resources), shaders(shader_assets) {}
        scene::RayGeometryMode const               ray_geometry_mode;
        scene::RayBuildSettings const              ray_build;
        std::shared_ptr<renderer::RenderResources> resources;
        std::filesystem::path                      shaders;
        std::unique_ptr<renderer::Renderer>        renderer;
        std::optional<renderer::InteractiveWorld>  pending_world;
        std::atomic<std::uint64_t>                 id{0};
        std::uint64_t                              submission = 0;
        renderer::PipelinePreparation::State       pipelines{};
        std::string                                detail;
        bool                                       focused = false;
        bool                                       retry_frame = false;
        bool                                       retry_overlay = false;
    };
    struct Request {
        std::shared_ptr<RenderView>               target;
        std::optional<renderer::InteractiveWorld> world;
        renderer::FrameOptions                    frame;
        scene::Camera                             camera;
        std::optional<scene::Bounds>              selection;
        std::vector<renderer::OverlayTriangle>    overlay;
        bool                                      reset = false, moved = false, retry = false;
        void prepare(SIZE size, ViewportWork& work, renderer::RenderDiagnosticContext context);
        void record(ViewportWork const& work, std::function<void()> const& next_submission) const;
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
    void invalidate_overlay() { overlay_dirty_ = true; }
    void retry_pipelines() { retry_ = dirty_ = true; }
    void camera_moved();

private:
    [[nodiscard]] bool needs_new_view(renderer::FrameOptions const& frame) const;
    void publish(ViewportScene staged, scene::RenderWorldSnapshot world, renderer::FrameOptions const& frame,
                 std::shared_ptr<RenderView> replacement = {}, bool retain_simulation = false);
    void sync_sky_clock(scene::SceneDocument const& document, assets::AssetDatabase const& database);
    [[nodiscard]] bool sky_clock_playing() const;
    scene::RenderWorldSnapshot extract_base_world(scene::SceneDocument const& document, assets::AssetDatabase const& database,
                                                  SceneDocumentViewState const& view);

    std::shared_ptr<RenderView>                 renderer_;
    std::optional<renderer::InteractiveWorld>   publication_;
    bool                                        reset_ = false, moved_ = false, retry_ = false;
    ViewportScene                               visibility_;
    renderer::PosePublisher                     pose_publisher_;
    scene::EntityId                             translating_ = 0;
    std::vector<bool>                           cylindrical_;
    scene::RenderWorldSnapshot                  world_;
    renderer::FrameOptions                      frame_;
    scene::AnimationSystem                      animation_{scene::AnimationSystem::Playback::Manual};
    std::unique_ptr<runtime::PlaySession>       simulation_;
    std::chrono::nanoseconds                    simulation_elapsed_{};
    std::shared_ptr<scene::AnimationExtraction> animation_cache_;
    std::uint64_t                               cached_pose_updates_ = 0;
    scene::EntityId                             clock_entity_ = 0;
    std::optional<scene::SkyClock>              authored_clock_, playback_clock_;
    double                                      playback_minutes_ = 0.0;
    bool                                        sky_pending_ = false;
    bool                                        animation_pending_ = false;
    bool                                        configuration_changed_ = true;
    bool                                        dirty_ = true;
    SIZE                                        extent_{};

    std::uint64_t drag_revision_ = 0;
    bool          overlay_dirty_ = true;
    bool          failed_ = false;
    bool          publication_pending_ = true;
};
} // namespace tajs::editor
