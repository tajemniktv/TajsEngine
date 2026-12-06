#pragma once

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/diagnostics/gpu_timestamps.h"
#include "engine/platform/hdr_image.h"
#include "engine/renderer/frame/frame_pipelines.h"
#include "engine/renderer/frame/frame_plan.h"
#include "engine/renderer/frame/frame_targets.h"
#include "engine/renderer/frame/viewport_overlay.h"
#include "engine/renderer/geometry/render_scene.h"
#include "engine/renderer/indirect/diffuse_probes.h"
#include "engine/renderer/reconstruction/view_history.h"
#include "engine/renderer/shadows/shadow_system.h"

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
            Renderer(graphics::Device & graphics, std::filesystem::path const & assets);
            ~Renderer();

            SceneUploadStats set_world(scene::EvaluatedWorld world, bool ray_queries);
            // Resize scene products between lists. The application's swap chain has an independent size.
            void             resize(unsigned width, unsigned height);
            // Record one scene frame into the Device's active direct list. Submit that list once, in order.
            // Scene publication and resizes take place between lists.
            void             record(
                    scene::Camera const &             camera,
                    FrameOptions                      requested,
                    scene::Bounds const *             selection = nullptr,
                    std::span <OverlayTriangle const> overlay   = {}
                    );
            // Rebuild the display preview's post-tonemap overlays from the last recorded scene products.
            void record_preview_overlay(scene::Bounds const * selection, std::span <OverlayTriangle const> overlay = {});
            // Read-only display-encoded UNORM image. Sample in this list after record, or in a later list on
            // this Device's direct queue. The renderer owns the resource and transitions it when recording.
            // Re-query after a resize, which returns an empty view until the new target has been recorded.
            // Recorded references on the direct queue outlive resize via fence retirement.
            PreviewTexture preview_texture() const;
            // Borrowed until the next scene publication. The compositor retains bindings
            // referenced by recorded commands for the lifetime of the submission.
            graphics::SampledTexture const * sampled_image(assets::ImageAsset const & image) const { return scene_ . sampled_image(image); }
            void draw(
                    scene::Camera const &             camera,
                    FrameOptions                      requested,
                    FrameDestination                  destination = FrameDestination::Offscreen,
                    scene::Bounds const *             selection   = nullptr,
                    std::span <OverlayTriangle const> overlay     = {}
                    );
            void                       reset_surface_history();
            std::vector <std::uint8_t> capture();
            SurfaceIdImage             capture_surface_ids();
            platform::LinearImage      capture_linear(Output output = Output::Lighting);
            unsigned                   path_samples() const { return history_ . path_samples(); }
            bool                       temporal_pending() const { return history_ . temporal_pending(); }
            PassTimings const &        timings() const { return timings_; }
            FramePlan const &          frame_plan() const { return last_plan_; }

        private:
            void draw_surfaces(ID3D12GraphicsCommandList & list);
            void finish_surface_frame(DirectX::XMFLOAT4X4 const & view_projection);
            void draw_visibility(ID3D12GraphicsCommandList & list, FrameOptions const & options, DirectX::XMMATRIX const & view_projection) const;
            void draw_occlusion(
                    ID3D12GraphicsCommandList & list,
                    DirectX::XMMATRIX const &   projection,
                    DirectX::XMMATRIX const &   inverse_view,
                    FrameOptions const &        options
                    ) const;
            void draw_lighting(ID3D12GraphicsCommandList & list, FrameOptions const & frame, DirectX::XMMATRIX const & inverse_view) const;
            void draw_sky(ID3D12GraphicsCommandList & list, DirectX::XMMATRIX const & inverse_view) const;
            void draw_reflections(ID3D12GraphicsCommandList & list, DirectX::XMMATRIX const & view_projection, bool hybrid) const;
            void draw_material_preview(ID3D12GraphicsCommandList & list, Output output) const;

            struct PreviewInputs
                {
                DirectX::XMFLOAT4X4 view_projection;
                float               near_distance_m, far_distance_m;
                unsigned            source;
                };

            void draw_preview(
                    ID3D12GraphicsCommandList &       list,
                    FramePlan const &                 plan,
                    PreviewInputs const &             inputs,
                    scene::Bounds const *             selection,
                    std::span <OverlayTriangle const> overlay
                    ) const;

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
            unsigned const           material_capacity_;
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
