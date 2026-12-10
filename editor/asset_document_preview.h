#pragma once

#include "editor/asset_preview_source.h"
#include "editor/workspace.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/ui/d3d12_compositor.h"
#include "engine/scene/animation.h"

#include <future>

namespace tajs::editor {
class AssetDocumentPreview {
public:
    AssetDocumentPreview(std::filesystem::path assets, std::shared_ptr<renderer::RenderResources> resources)
        : assets_(std::move(assets)), resources_(std::move(resources)) {}
    ~AssetDocumentPreview();

    // Prepare uploads and target sizes before starting the host's command list.
    void prepare(assets::AssetId asset, std::shared_ptr<assets::AssetDatabase const> database, unsigned width, unsigned height,
                 std::unordered_set<scene::EntityId> const* hidden = nullptr, scene::EntityId selected = {},
                 scene::DescriptorBinding descriptor_binding = scene::DescriptorBinding::Automatic);
    [[nodiscard]] std::optional<scene::EntityId> pick(ui::Point normalized) const;
    [[nodiscard]] scene::Camera camera() const;
    [[nodiscard]] scene::RenderWorldSnapshot const& world() const { return world_; }
    void set_overlay(std::span<renderer::OverlayTriangle const> overlay);
    void stage_composition(scene::LevelDocument const& resolved);
    void clear_stage(bool committed = false);
    void set_drag_world(scene::RenderWorldSnapshot const* preview, std::uint64_t revision);
    bool input(ui::InputEvent const& event);
    bool frame(scene::EntityId entity = 0);
    [[nodiscard]] LiveAssetPreview state() const;
    void record(std::vector<ui::ImageBinding>& images);
    void tick_animation(float elapsed);
    void animation_play(scene::EntityId player, bool playing);
    void animation_seek(scene::EntityId player, float seconds);
    void submitted(std::uint64_t submission) { submission_ = submission; }
    void set_diagnostic_context(renderer::RenderDiagnosticContext context) {
        if (renderer_)
            renderer_->set_diagnostic_context(context);
    }
    [[nodiscard]] std::uint64_t diagnostics_id() const { return renderer_ ? renderer_->diagnostics_id() : 0; }
    [[nodiscard]] std::uint64_t scene_image_id() const { return renderer_ ? renderer_->last_recorded_frame_id() : 0; }
    void release_inactive_resources();
    [[nodiscard]] bool has_render_resources() const { return renderer_ || image_.resource; }
    [[nodiscard]] bool wants_frame() const { return dirty_ || overlay_dirty_ || pending_.valid() || animation_pending_; }

private:
    void publish(AssetPreviewSource source);
    void release_image() noexcept;
    void orbit(float dx, float dy);

    std::filesystem::path                        assets_;
    std::shared_ptr<renderer::RenderResources>   resources_;
    std::shared_ptr<assets::AssetDatabase const> database_;
    std::vector<assets::AssetId>                 dependencies_;
    assets::AssetId                              asset_;
    std::unordered_set<scene::EntityId>          hidden_;
    std::future<AssetPreviewSource>              pending_;
    std::uint64_t                                requested_ = 0, running_ = 0;
    std::unique_ptr<renderer::Renderer>          renderer_;
    scene::DescriptorBinding                     descriptor_binding_ = scene::DescriptorBinding::Automatic;
    scene::RenderWorldSnapshot                   world_;
    scene::EntityWorld                           graph_;
    scene::AnimationSystem                       animation_;
    std::uint64_t                                submission_ = 0;
    std::uint64_t                                drag_revision_ = 0;
    bool                                         animation_pending_ = false;
    std::optional<scene::EntityWorld>            staged_graph_;
    std::vector<renderer::OverlayTriangle>       overlay_;
    scene::EntityId                              selected_ = 0;
    graphics::SampledTexture                     image_;
    ui::Size                                     image_extent_;
    scene::Camera                                fitted_;
    scene::Camera                                latest_fit_;
    DirectX::XMFLOAT3                            center_{};
    DirectX::XMFLOAT3                            latest_center_{};
    float                                        distance_ = 1.F, yaw_ = 0.F, pitch_ = 0.F, zoom_ = 1.F;
    ui::Point                                    pan_{};
    bool                                         interactive_ = false;
    bool                                         dirty_ = false;
    bool                                         overlay_dirty_ = false;
    bool                                         has_frame_ = false;
    std::string                                  diagnostic_;
    bool                                         pipelines_ready_ = false;
};
} // namespace tajs::editor
