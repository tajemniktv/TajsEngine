#pragma once

#include "editor/asset_preview_source.h"
#include "editor/workspace.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/ui/d3d12_compositor.h"

#include <future>

namespace tajs::editor {
class AssetDocumentPreview {
public:
    AssetDocumentPreview(std::filesystem::path assets, std::shared_ptr<renderer::RenderResources> resources)
        : assets_(std::move(assets)), resources_(std::move(resources)) {}
    ~AssetDocumentPreview();

    // Prepare uploads and target sizes before starting the host's command list.
    void prepare(assets::AssetId asset, std::shared_ptr<assets::AssetDatabase const> database, unsigned width, unsigned height,
                 std::unordered_set<scene::EntityId> const* hidden = nullptr, scene::EntityId selected = {});
    [[nodiscard]] std::optional<scene::EntityId> pick(ui::Point normalized) const;
    bool input(ui::InputEvent const& event);
    bool frame();
    [[nodiscard]] LiveAssetPreview state() const;
    void record(std::vector<ui::ImageBinding>& images);
    void release_inactive_resources();
    [[nodiscard]] bool has_render_resources() const { return renderer_ || image_.resource; }
    [[nodiscard]] bool wants_frame() const { return dirty_ || pending_.valid(); }

private:
    void publish(AssetPreviewSource source);
    void release_image() noexcept;
    void orbit(float dx, float dy);
    [[nodiscard]] scene::Camera camera() const;

    std::filesystem::path                        assets_;
    std::shared_ptr<renderer::RenderResources>   resources_;
    std::shared_ptr<assets::AssetDatabase const> database_;
    std::vector<assets::AssetId>                 dependencies_;
    assets::AssetId                              asset_;
    std::unordered_set<scene::EntityId>          hidden_;
    std::future<AssetPreviewSource>              pending_;
    std::uint64_t                                requested_ = 0, running_ = 0;
    std::unique_ptr<renderer::Renderer>          renderer_;
    scene::RenderWorldSnapshot                   world_;
    scene::EntityId                              selected_ = 0;
    graphics::SampledTexture                     image_;
    ui::Size                                     image_extent_;
    scene::Camera                                fitted_;
    DirectX::XMFLOAT3                            center_{};
    float                                        distance_ = 1.F, yaw_ = 0.F, pitch_ = 0.F, zoom_ = 1.F;
    ui::Point                                    pan_{};
    bool                                         interactive_ = false;
    bool                                         dirty_ = false;
    bool                                         has_frame_ = false;
    std::string                                  diagnostic_;
};
} // namespace tajs::editor
