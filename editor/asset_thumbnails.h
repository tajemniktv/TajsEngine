#pragma once

#include "editor/workspace.h"
#include "engine/platform/image.h"
#include "engine/scene/render_world.h"
#include "engine/scene/render_settings.h"
#include "engine/renderer/diagnostics/completed_frame.h"
#include "engine/ui/d3d12_compositor.h"

#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <unordered_map>
#include <variant>
#include <wrl/client.h>

namespace tajs::renderer {
class Renderer;
class RenderResources;
}

namespace tajs::editor {

class AssetThumbnails {
public:
    AssetThumbnails(std::filesystem::path assets, std::shared_ptr<renderer::RenderResources> resources);
    ~AssetThumbnails();

    void set_database(std::shared_ptr<assets::AssetDatabase const> database);
    [[nodiscard]] AssetPreviewStatus status(assets::AssetId id) const;
    template <class Publish> void publish_status(Publish publish) const {
        for (auto const& [id, entry] : entries_)
            publish(id, status(id));
    }
    // Finish worker requests and publish a preview scene between command lists.
    bool prepare(graphics::Device& device, scene::DescriptorBinding descriptor_binding = scene::DescriptorBinding::Automatic);
    [[nodiscard]] bool pending() const;
    void clear();
    void set_diagnostic_context(renderer::RenderDiagnosticContext context) { diagnostic_context_ = context; }
    void append(graphics::Device& device, ID3D12GraphicsCommandList& list, ui::DrawList const& draw,
                std::unordered_map<ui::TextureId, assets::AssetId> const& tokens, std::vector<ui::ImageBinding>& images);

private:
    using Product = std::variant<platform::RgbaImage, scene::RenderWorldSnapshot>;
    struct Request {
        assets::AssetId id;
        std::uint64_t   ticket;
    };
    struct Entry {
        std::vector<assets::AssetId>           dependencies;
        std::optional<platform::RgbaImage>     pixels;
        Microsoft::WRL::ComPtr<ID3D12Resource> texture;
        std::string                            diagnostic;
        std::uint64_t                          ticket = 0;
        std::uint64_t                          used = 0;
    };
    struct Pending {
        Request              request;
        std::future<Product> result;
    };
    struct Prepared {
        Request                    request;
        scene::RenderWorldSnapshot world;
    };
    struct Draw {
        Request       request;
        scene::Camera camera;
        bool          pipelines_ready = false;
    };

    [[nodiscard]] Entry* find(Request request);
    void fail(Request request, std::string diagnostic);
    void start(assets::AssetId id);
    void render(graphics::Device& device, ID3D12GraphicsCommandList& list);

    std::shared_ptr<renderer::RenderResources>                      resources_;
    std::filesystem::path                                           assets_;
    std::shared_ptr<assets::AssetDatabase const>                    database_;
    std::unique_ptr<renderer::Renderer>                             renderer_;
    scene::DescriptorBinding                                        descriptor_binding_ = scene::DescriptorBinding::Automatic;
    std::unordered_map<assets::AssetId, Entry, assets::AssetIdHash> entries_;
    std::optional<Pending>                                          pending_;
    std::optional<Prepared>                                         prepared_;
    std::optional<Draw>                                             draw_;
    std::uint64_t                                                   frame_ = 0;
    std::uint64_t                                                   next_ticket_ = 1;
    bool                                                            changed_ = false;
    renderer::RenderDiagnosticContext                               diagnostic_context_;
};
} // namespace tajs::editor
