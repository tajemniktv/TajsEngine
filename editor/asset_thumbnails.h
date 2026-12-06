#pragma once

#include "engine/platform/image.h"
#include "engine/assets/asset_database.h"
#include "engine/ui/d3d12_compositor.h"
#include "engine/ui/tajs_ui.h"

#include <future>
#include <optional>
#include <unordered_map>
#include <wrl/client.h>

namespace tajs::editor
    {
    class Workspace;

    // A small projection and thumbnail cache with independent scene, camera, and
    // lighting. The worker only produces display-space pixels.
    class AssetThumbnails
        {
        public:
            bool poll();
            [[nodiscard]] bool pending() const { return pending_ . has_value(); }
            void clear();
            void append(
                    graphics::Device &               device,
                    ID3D12GraphicsCommandList &      list,
                    ui::DrawList const &             draw,
                    assets::AssetDatabase const &    database,
                    Workspace const &                workspace,
                    std::vector <ui::ImageBinding> & images
                    );

        private:
            struct Entry
                {
                std::optional <platform::RgbaImage>     pixels;
                Microsoft::WRL::ComPtr <ID3D12Resource> texture;
                std::uint64_t                           used = 0;
                };

            struct Pending
                {
                ui::TextureId                                     id;
                std::uint64_t                                     epoch;
                std::future <std::optional <platform::RgbaImage>> result;
                };

            std::unordered_map <ui::TextureId, Entry> entries_;
            std::optional <Pending>                   pending_;
            std::uint64_t                             frame_ = 0;
            std::uint64_t                             epoch_ = 0;
        };
    } // namespace tajs::editor
