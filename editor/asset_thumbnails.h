#pragma once

#include "engine/platform/image.h"
#include "engine/scene/project_assets.h"
#include "engine/ui/d3d12_compositor.h"
#include "engine/ui/tajs_ui.h"

#include <future>
#include <optional>
#include <unordered_map>
#include <wrl/client.h>

namespace tajs::editor {

// A small projection and thumbnail cache with independent scene, camera, and
// lighting. The worker only produces display-space pixels.
class AssetThumbnails {
public:
    bool poll();
    bool pending() const { return pending_.has_value(); }
    void clear();
    void invalidate(const std::filesystem::path &source);
    void append(graphics::Device &device, ID3D12GraphicsCommandList &list, const ui::DrawList &draw,
                std::span<const scene::ProjectAsset> assets, std::vector<ui::ImageBinding> &images);

private:
    struct Entry {
        std::filesystem::path source;
        std::optional<platform::RgbaImage> pixels;
        Microsoft::WRL::ComPtr<ID3D12Resource> texture;
        std::uint64_t used = 0;
    };
    struct Pending {
        scene::AssetId id;
        std::future<std::optional<platform::RgbaImage>> result;
    };
    std::unordered_map<scene::AssetId, Entry> entries_;
    std::optional<Pending> pending_;
    std::uint64_t frame_ = 0;
};

} // namespace tajs::editor
