#pragma once

#include "engine/graphics/d3d12/device.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/renderer/frame/frame_pipelines.h"
#include "engine/renderer/frame/frame_targets.h"
#include "engine/renderer/frame/viewport_overlay.h"
#include "engine/renderer/geometry/render_scene.h"
#include "engine/renderer/shadows/shadow_system.h"
#include "engine/renderer/indirect/diffuse_probes.h"
#include "engine/renderer/reconstruction/view_history.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/diagnostics/gpu_timestamps.h"

#include <array>
#include <span>

namespace tajs::renderer
    {
    struct SurfaceIdImage
        {
        unsigned                      width;
        unsigned                      height;
        std::vector <scene::EntityId> pixels;
        };

    class Renderer
        {
        public:
            Renderer(graphics::Device & graphics, const std::filesystem::path & assets);
            ~Renderer();

            SceneUploadStats set_world(scene::EvaluatedWorld world, bool ray_queries);
            // Resize scene products between lists. The application's swap chain has an independent size.
            void             resize(unsigned width, unsigned height);
            // Record one scene frame into the Device's active direct list. Submit that list once, in order.
            // Scene publication and resizes take place between lists.
            void             record(
                    const scene::Camera &             camera,
                    FrameOptions                      options,
                    const scene::Bounds *             selection = nullptr,
                    std::span <const OverlayTriangle> overlay   = {}
                    );
            // Rebuild the display preview's post-tonemap overlays from the last recorded scene products.
            void record_preview_overlay(const scene::Bounds * selection, std::span <const OverlayTriangle> overlay = {});
            // Read-only display-encoded UNORM image. Sample in this list after record, or in a later list on
            // this Device's direct queue. The renderer owns the resource and transitions it when recording.
            // Re-query after a resize, which returns an empty view until the new target has been recorded.
            // Recorded references on the direct queue outlive resize via fence retirement.
            PreviewTexture preview_texture() const;
            // Borrowed until the next scene publication. The compositor retains bindings
            // referenced by recorded commands for the lifetime of the submission.
            const graphics::SampledTexture * sampled_image(const assets::ImageAsset & image) const { return scene_ . sampled_image(image); }
            void draw(
                    const scene::Camera &             camera,
                    FrameOptions                      options,
                    FrameDestination                  destination = FrameDestination::Offscreen,
                    const scene::Bounds *             selection   = nullptr,
                    std::span <const OverlayTriangle> overlay     = {}
                    );
            void                       reset_surface_history();
            std::vector <std::uint8_t> capture();
            SurfaceIdImage             capture_surface_ids();
            platform::LinearImage      capture_linear(Output output = Output::Lighting);
            unsigned                   path_samples() const { return history_ . path_samples(); }
            bool                       temporal_pending() const { return history_ . temporal_pending(); }
            const PassTimings &        timings() const { return timings_; }
            const FramePlan &          frame_plan() const { return last_plan_; }

        private:
            void draw_surfaces(ID3D12GraphicsCommandList & list);
            void finish_surface_frame(const DirectX::XMFLOAT4X4 & view_projection);
            void draw_visibility(ID3D12GraphicsCommandList & list, FrameOptions options, const DirectX::XMMATRIX & view_projection);
            void draw_occlusion(
                    ID3D12GraphicsCommandList & list,
                    const DirectX::XMMATRIX &   projection,
                    const DirectX::XMMATRIX &   inverse_view,
                    FrameOptions                options
                    );
            void draw_lighting(ID3D12GraphicsCommandList & list, FrameOptions options, const DirectX::XMMATRIX & inverse_view);
            void draw_sky(ID3D12GraphicsCommandList & list, const DirectX::XMMATRIX & inverse_view);
            void draw_reflections(ID3D12GraphicsCommandList & list, const DirectX::XMMATRIX & view_projection, bool hybrid);
            void draw_material_preview(ID3D12GraphicsCommandList & list, Output output);

            struct PreviewInputs
                {
                DirectX::XMFLOAT4X4 view_projection;
                float               near_distance_m, far_distance_m;
                unsigned            source;
                };

            void draw_preview(
                    ID3D12GraphicsCommandList &       list,
                    const FramePlan &                 plan,
                    const PreviewInputs &             inputs,
                    const scene::Bounds *             selection,
                    std::span <const OverlayTriangle> overlay
                    );

            graphics::Device & graphics_;
            PassTimings        timings_;
            FramePlan          last_plan_;
            PreviewInputs      last_preview_inputs_{};

            struct FrameSlot
                {
                graphics::GpuTimestamps                                 timestamps;
                Microsoft::WRL::ComPtr <ID3D12Resource>                 constants;
                std::array <bool, static_cast <unsigned>(Stage::Count)> stages{};
                bool                                                    submitted = false;

                explicit FrameSlot(graphics::Device & device);
                void     read_timings(PassTimings & timings) const;
                };

            std::vector <FrameSlot>  frame_slots_;
            const unsigned           material_capacity_;
            graphics::DescriptorHeap rtvs_, dsvs_, srvs_, material_samplers_;
            RenderScene              scene_;
            ShadowSystem             shadows_;
            FramePipelines           pipelines_;
            FrameTargets             targets_;
            DiffuseProbes            probes_;
            ViewHistory              history_;
            DirectX::XMFLOAT4X4      previous_surface_view_{};
            bool                     previous_surface_valid_ = false;
            bool                     camera_culling_         = false;
        };
    } // namespace tajs::renderer
