#pragma once

#include "editor/asset_preview_source.h"
#include "editor/workspace.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/ui/d3d12_compositor.h"

#include <functional>
#include <future>
#include <utility>

namespace tajs::assets {
struct CookedCollision;
}

namespace tajs::editor {
class AssetDocumentPreview {
public:
    AssetDocumentPreview(std::filesystem::path assets, std::shared_ptr<renderer::RenderResources> resources, std::uint64_t view_id)
        : assets_(std::move(assets)), resources_(std::move(resources)), publication_(view_id) {}
    ~AssetDocumentPreview();

    // Prepare uploads and target sizes before starting the host's command list.
    void prepare(assets::AssetId asset, std::shared_ptr<assets::AssetDatabase const> database, unsigned width, unsigned height,
                 scene::DescriptorBinding descriptor_binding = scene::DescriptorBinding::Automatic, bool show_collision = false,
                 bool regenerate_collision = false);
    [[nodiscard]] scene::Camera camera() const;
    [[nodiscard]] scene::RenderWorldSnapshot const& world() const { return world_; }
    void set_drag_world(scene::RenderWorldSnapshot const* preview, std::uint64_t revision);
    bool input(ui::InputEvent const& event);
    bool frame();
    [[nodiscard]] LiveAssetPreview state() const;
    using Recording = std::function<void(std::vector<ui::ImageBinding>&)>;
    Recording snapshot();
    void accept_recording() {
        if (std::exchange(recorded_, false))
            has_frame_ = true;
        else if (record_requested_)
            dirty_ = true;
        record_requested_ = false;
    }

    void set_diagnostic_context(renderer::RenderDiagnosticContext context) {
        if (publication_.active().request_id && !drag_revision_) {
            context.publication = publication_.active();
        }
        if (renderer_) {
            renderer_->set_diagnostic_context(context);
        }
    }
    [[nodiscard]] std::uint64_t diagnostics_id() const { return renderer_ ? renderer_->diagnostics_id() : 0; }
    [[nodiscard]] std::uint64_t scene_image_id() const { return renderer_ ? renderer_->last_recorded_frame_id() : 0; }
    void release_inactive_resources();
    [[nodiscard]] bool has_render_resources() const { return renderer_ || image_.resource; }
    [[nodiscard]] bool wants_frame() const { return dirty_ || pending_.valid() || pending_collision_.valid(); }

private:
    void prepare_collision(bool visible, bool regenerate);
    void publish(AssetPreviewSource source);
    void release_image() noexcept;
    void orbit(float dx, float dy);

    std::filesystem::path                                              assets_;
    std::shared_ptr<renderer::RenderResources>                         resources_;
    std::shared_ptr<assets::AssetDatabase const>                       database_;
    std::vector<assets::AssetId>                                       dependencies_;
    assets::AssetId                                                    asset_;
    std::future<AssetPreviewSource>                                    pending_;
    std::shared_future<std::shared_ptr<assets::CookedCollision const>> pending_collision_;
    std::shared_ptr<assets::CookedCollision const>                     collision_;
    std::string                                                        collision_status_;
    bool                                                               regenerate_collision_ = false;
    std::uint64_t                                                      requested_ = 0, running_ = 0;
    diagnostics::PublicationTracker                                    publication_;
    std::shared_ptr<renderer::Renderer>                                renderer_;
    scene::DescriptorBinding                                           descriptor_binding_ = scene::DescriptorBinding::Automatic;
    scene::RenderWorldSnapshot                                         world_;
    std::uint64_t                                                      drag_revision_ = 0;
    graphics::SampledTexture                                           image_;
    ui::Size                                                           image_extent_;
    scene::Camera                                                      fitted_;
    scene::Camera                                                      latest_fit_;
    DirectX::XMFLOAT3                                                  center_{};
    DirectX::XMFLOAT3                                                  latest_center_{};
    float                                                              distance_ = 1.F, yaw_ = 0.F, pitch_ = 0.F, zoom_ = 1.F;
    ui::Point                                                          pan_{};
    bool                                                               interactive_ = false;
    bool                                                               dirty_ = false;
    bool                                                               has_frame_ = false;
    std::string                                                        diagnostic_;
    bool                                                               recorded_ = false, record_requested_ = false;
    std::optional<scene::RenderWorldSnapshot>                          drag_world_;
    bool                                                               pipelines_ready_ = false;
};
} // namespace tajs::editor
