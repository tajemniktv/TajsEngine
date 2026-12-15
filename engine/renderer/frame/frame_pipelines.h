#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/renderer/frame/frame_options.h"
#include "engine/renderer/geometry/primitive_pipeline.h"

#include <filesystem>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace tajs::graphics {
class Device;
}

namespace tajs::renderer {
struct FramePlan;
class RenderResources;

// All interactive views of a device share one compiler worker. Driver calls use
// a retained native device and never touch the graphics queue or a render view.
class FramePipelineWorker {
public:
    FramePipelineWorker();
    ~FramePipelineWorker();
    void enqueue(std::stop_token cancel, std::move_only_function<void()> task);

private:
    struct Job {
        std::stop_token                 cancel;
        std::move_only_function<void()> run;
    };
    void run();

    std::mutex mutex_;

    std::deque<Job>   queue_;
    std::future<void> worker_;
    bool              active_{};
};

struct PipelinePreparation {
    enum class State { Ready, Pending, Failed };
    State            state = State::Ready;
    std::string_view detail;
};

template <class Product> class PipelineJob {
public:
    ~PipelineJob() { cancel(); }

    template <class Build, class Publish>
    PipelinePreparation poll(FramePipelineWorker* worker, bool wait, char const* operation, Build build, Publish publish,
                             std::optional<Product>* shared = nullptr) {
        using State = PipelinePreparation::State;
        try {
            if (shared && *shared) {
                cancel();
                publish(**shared);
                return {};
            }
            if (!failure_.empty())
                return {State::Failed, failure_};
            if (!pending_.valid() && !wait) {
                cancel_ = std::stop_source{};
                auto                          token = cancel_.get_token();
                std::packaged_task<Product()> task([build = std::move(build), token]() mutable { return build(token); });
                pending_ = task.get_future();
                worker->enqueue(token, std::move(task));
            }
            if (!wait && pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return {State::Pending, operation};
            auto result = pending_.valid() ? pending_.get() : build({});
            if (shared)
                *shared = result;
            publish(std::move(result));
            return {};
        } catch (std::exception const& error) {
            cancel();
            failure_ = std::string(operation) + ": " + error.what();
            return {State::Failed, failure_};
        }
    }

    void cancel() {
        cancel_.request_stop();
        pending_ = {};
    }
    void retry() { failure_.clear(); }

private:
    std::future<Product> pending_;
    std::stop_source     cancel_{std::nostopstate};
    std::string          failure_;
};

class FramePipelines {
public:
    FramePipelines(RenderResources& resources, std::filesystem::path const& assets, unsigned material_capacity,
                   graphics::DescriptorHeap const& material_samplers);

private:
    friend class Renderer;

    [[nodiscard]] PrimitivePipelines geometry(ID3D12PipelineState* triangles) const;
    PipelinePreparation prepare(FramePlan const& plan, NonTriangleTopologies nontriangles, bool refractive, bool blended, bool ray_counters,
                                bool wait);
    void retry();

    using Pipeline = Microsoft::WRL::ComPtr<ID3D12PipelineState>;
    using NativeDevice = Microsoft::WRL::ComPtr<ID3D12Device>;
    using Signature = Microsoft::WRL::ComPtr<ID3D12RootSignature>;
    struct Recipe {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC description;
        std::filesystem::path              vertex, pixel;
        char const*                        operation;
        wchar_t const*                     name = nullptr;
        bool                               geometry;
        bool                               instrumented = false;
    };
    using Variants = std::array<Pipeline, 2>;
    struct Entry {
        Recipe                recipe;
        std::size_t           cache_index;
        PipelineJob<Pipeline> job;
        Variants              variants;
    };
    struct LayerKernels {
        Pipeline ordered, refractive, blended;
    };
    // Index zero is the general walk. Only cost-qualified passes have
    // extra permutations, all selected from the effective mesh encoding.
    static constexpr std::array layout_suffixes{"", "-compressed8", "-compact8"};
    template <typename T> using LayoutSet = std::array<T, layout_suffixes.size()>;
    static unsigned walk_index(FrameOptions const& frame) {
        switch (frame.ray_build.traversal) {
            case scene::RayTraversalMethod::Compressed8:
                return 1U;
            case scene::RayTraversalMethod::Compact8:
                return 2U;
            default:
                return 0U;
        }
    }
    LayoutSet<LayerKernels> layers_;
    LayerKernels            raster_layers_;
    LayoutSet<Pipeline>     primary_lighting_inline_, primary_visibility_, ray_visibility_, ray_ao_, ray_reflections_;
    [[nodiscard]] auto& occlusion_pipeline(this auto& self, FrameOptions const& frame) {
        if (!frame.ray_ambient_occlusion)
            return self.occlusion_pipeline_;
        return self.ray_ao_[walk_index(frame)];
    }
    [[nodiscard]] auto& reflection_pipeline(this auto& self, FrameOptions const& frame, bool counters) {
        if (frame.specular_indirect == scene::SpecularIndirect::RayTraced) {
            if (counters)
                return self.ray_reflection_counters_;
            return self.ray_reflections_[walk_index(frame)];
        }
        if (frame.specular_indirect == scene::SpecularIndirect::ScreenThenRays)
            return counters ? self.screen_then_rays_reflection_counters_ : self.screen_then_rays_reflections_pipeline_;
        return self.reflections_pipeline_;
    }
    [[nodiscard]] auto& layer_kernels(this auto& self, FrameOptions const& frame) {
        return traces_shadows(frame.technique) ? self.layers_[walk_index(frame)] : self.raster_layers_;
    }
    [[nodiscard]] Pipeline& primary_lighting_pipeline(FramePlan const& plan, unsigned mask);
    [[nodiscard]] auto& visibility_pipeline(this auto& self, FrameOptions const& frame, bool nontriangle_tail = false) {
        bool const receiver = frame.shadow_receiver.has_value();
        if (!nontriangle_tail && resolves_map_visibility(frame))
            return receiver ? self.receiver_resolved_map_visibility_ : self.resolved_map_visibility_;
        if (!receiver && frame.technique == Technique::RayTraced) {
            return uses_primary_visibility_pass(frame) ? self.primary_visibility_[walk_index(frame)]
                                                       : self.ray_visibility_[walk_index(frame)];
        }
        if (uses_primary_visibility_pass(frame)) {
            return receiver ? self.receiver_primary_visibility_pipeline_ : self.primary_visibility_[0];
        }
        auto& pipelines = receiver ? self.receiver_visibility_pipelines_ : self.visibility_pipelines_;
        return pipelines[static_cast<unsigned>(frame.technique)];
    }
    [[nodiscard]] Pipeline& lighting_pipeline(FramePlan const& plan, bool visibility, unsigned mask);
    [[nodiscard]] std::string lighting_shader(FramePlan const& plan);
    [[nodiscard]] Pipeline& path_pipeline(FramePlan const& plan, bool instrumented);
    Pipeline            receiver_lights_pipeline_;
    LayoutSet<Pipeline> raster_local_masks_, visibility_local_masks_;
    [[nodiscard]] Pipeline& local_mask_pipeline(FramePlan const& plan);
    Pipeline secondary_probes_, secondary_screen_then_rays_, secondary_rays_;
    Pipeline screen_then_rays_reflection_counters_, ray_reflection_counters_;
    [[nodiscard]] std::string path_shader(FramePlan const& plan, bool instrumented);
    static Pipeline compile(Recipe const& recipe, ID3D12Device& device, bool warm, std::stop_token cancel);
    static Signature create_ray_diagnostic_root(ID3D12Device& device, std::vector<std::byte> const& root_bytes);
    PipelinePreparation prepare_ray_diagnostics(bool wait);

    NativeDevice                                    device_;
    FramePipelineWorker*                            worker_;
    std::map<Pipeline*, Entry>                      entries_;
    PipelineJob<Signature>                          ray_job_;
    std::vector<std::byte>                          root_signature_bytes_;
    std::map<ID3D12PipelineState*, Variants const*> topology_pipelines_;
    bool                                            warm_validation_;
    std::vector<Pipeline>*                          cache_;

    Microsoft::WRL::ComPtr<ID3D12RootSignature>    root_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>    ray_diagnostic_root_;
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> identity_draws_;
    struct PathKernels {
        std::array<Pipeline, 2> optical, opaque, thin, light_trial;
    };
    LayoutSet<PathKernels> paths_;
    using LightingSet = std::array<Pipeline, 8>;
    struct LightingKernels {
        LightingSet general, no_local_rays;
        [[nodiscard]] auto& select(this auto& self, bool trace) { return trace ? self.general : self.no_local_rays; }
    };
    LightingKernels                             raster_lighting_, primary_lighting_, visibility_lighting_;
    Pipeline                                    screen_diffuse_composition_pipeline_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> shadow_pipeline_, local_shadow_pipeline_, preview_pipeline_, outline_pipeline_,
        overlay_pipeline_, occlusion_pipeline_, surface_pipeline_, reflections_pipeline_, material_pipeline_, sky_pipeline_, transmittance_,
        multiple_scattering_, sky_radiance_, sky_filter_, screen_then_rays_reflections_pipeline_, temporal_pipeline_, probe_pipeline_,
        composition_pipeline_, path_denoise_pipeline_, path_phase_pipeline_, shared_surface_pipeline_, software_primary_pipeline_,
        primary_material_pipeline_, blended_refraction_depth_pipeline_, visibility_identity_pipeline_, visibility_depth_pipeline_,
        visibility_resolve_shared_pipeline_, surface_prepassed_pipeline_, shared_surface_prepassed_pipeline_;
    Pipeline                                material_resolve_, resolved_lighting_, compact_lighting_, visibility_material_;
    std::array<Pipeline, 16>                visibility_guides_;
    std::array<Pipeline, techniques.size()> visibility_pipelines_, receiver_visibility_pipelines_;
    Pipeline    receiver_primary_visibility_pipeline_, resolved_map_visibility_, receiver_resolved_map_visibility_;
    LightingSet receiver_raster_lighting_, receiver_visibility_lighting_;
};
} // namespace tajs::renderer
