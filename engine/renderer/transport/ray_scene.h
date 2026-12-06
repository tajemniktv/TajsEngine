#pragma once

#include "engine/graphics/memory/static_upload.h"
#include "engine/renderer/frame/frame_options.h"
#include "engine/renderer/geometry/scene.h"
#include "engine/renderer/transport/ray_acceleration.h"

namespace tajs::graphics
    {
    class DescriptorHeap;
    }

namespace tajs::renderer
    {
    class RayScene
        {
        public:
            struct Publication
                {
                std::array <std::optional <unsigned>, 5> counts;
                std::vector <std::byte>                  materials;
                };

            RayScene(graphics::Device & graphics, graphics::DescriptorHeap const & srvs);
            Publication prepare(
                    std::span <RayInstanceInput const>           placements,
                    std::span <InstanceData const>               instances,
                    std::vector <graphics::StaticBufferUpload> & uploads,
                    SceneUploadStats &                           stats
                    );
            void retiring_resources(Publication const & publication, std::vector <ID3D12Resource *> & resources) const;
            void publish(Publication publication, std::span <Microsoft::WRL::ComPtr <ID3D12Resource>> buffers);

            void invalidate() { ready_ = false; }
            [[nodiscard]] bool ready() const { return ready_; }
            [[nodiscard]] bool has_geometry() const { return ready_ && resources_ . front() != nullptr; }

        private:
            graphics::Device &                                      graphics_;
            graphics::DescriptorHeap const &                        srvs_;
            RayAcceleration                                         acceleration_;
            std::vector <std::byte>                                 material_bytes_;
            std::array <Microsoft::WRL::ComPtr <ID3D12Resource>, 5> resources_;
            bool                                                    ready_           = false;
            bool                                                    rebuild_buffers_ = true;
        };
    } // namespace tajs::renderer
