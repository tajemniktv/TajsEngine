#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/renderer/frame/frame_options.h"

namespace tajs::graphics
    {
    class Device;
    }

namespace tajs::renderer
    {
    struct FramePipelines
        {
        FramePipelines(
                graphics::Device &               graphics,
                std::filesystem::path const &    assets,
                unsigned                         material_capacity,
                graphics::DescriptorHeap const & material_samplers
                );

        Microsoft::WRL::ComPtr <ID3D12RootSignature> root_;
        Microsoft::WRL::ComPtr <ID3D12PipelineState> shadow_pipeline_, local_shadow_pipeline_, lighting_pipeline_, preview_pipeline_,
                                                     outline_pipeline_, overlay_pipeline_, occlusion_pipeline_, ray_ao_pipeline_,
                                                     surface_pipeline_,
                                                     reflections_pipeline_, material_pipeline_, sky_pipeline_,
                                                     path_pipeline_, hybrid_reflections_pipeline_, temporal_pipeline_, probe_pipeline_;
        std::array <Microsoft::WRL::ComPtr <ID3D12PipelineState>, techniques . size()> visibility_pipelines_;
        };
    } // namespace tajs::renderer
