#pragma once

#include "engine/renderer/transport/path_wave.h"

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
    void enqueue(std::stop_token cancel, std::move_only_function<void() noexcept> task);

private:
    struct Job {
        std::stop_token                          cancel;
        std::move_only_function<void() noexcept> run;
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
                // The packaged task reports build failures through pending_.
                worker->enqueue(token, [task = std::move(task)]() mutable noexcept { task(); });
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
    FramePipelines(RenderResources& resources, std::filesystem::path const& assets, graphics::DescriptorHeap const& material_samplers);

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
        std::filesystem::path              vertex, shader;
        char const*                        operation;
        wchar_t const*                     name = nullptr;
        bool                               geometry;
        bool                               instrumented = false;
        bool                               compute = false;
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
    static constexpr std::array layout_suffixes{"", "-compressed8"};
    template <typename T> using LayoutSet = std::array<T, layout_suffixes.size()>;
    static unsigned walk_index(FrameOptions const& frame) {
        switch (frame.ray_build.traversal) {
            case scene::RayTraversalMethod::Compressed8:
                return 1U;
            default:
                return 0U;
        }
    }
    LayoutSet<LayerKernels> layers_;
    LayerKernels            raster_layers_;
    LayoutSet<Pipeline>     primary_visibility_, ray_visibility_, ray_ao_, ray_reflections_;
    LayoutSet<Pipeline>     projected_ray_visibility_;
    [[nodiscard]] auto& occlusion_pipeline(this auto& self, FrameOptions const& frame, bool counters) {
        if (counters && frame.ray_ambient_occlusion)
            return self.ray_ao_counters_;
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
        return self.reflections_pipeline_;
    }
    [[nodiscard]] auto& layer_kernels(this auto& self, FrameOptions const& frame) {
        return traces_shadows(frame.technique) ? self.layers_[walk_index(frame)] : self.raster_layers_;
    }
    [[nodiscard]] Pipeline& primary_lighting_pipeline(FramePlan const& plan, unsigned mask);
    [[nodiscard]] auto& visibility_pipeline(this auto& self, FrameOptions const& frame, bool counters) {
        bool const receiver = frame.shadow_receiver.has_value();
        bool const projected = frame.mesh_page_budget_kib && !frame.match_camera_geometry;
        if (resolves_map_visibility(frame)) {
            if (receiver)
                return self.receiver_resolved_map_visibility_;
            return projected ? self.projected_map_visibility_ : self.resolved_map_visibility_;
        }
        if (uses_primary_visibility_pass(frame))
            return receiver ? self.receiver_primary_visibility_pipeline_
                            : self.primary_visibility_[frame.technique == Technique::RayTraced ? walk_index(frame) : 0U];
        if (receiver)
            return self.receiver_ray_visibility_;
        if (counters) {
            return projected ? self.projected_ray_visibility_counters_ : self.ray_visibility_counters_;
        }
        return (projected ? self.projected_ray_visibility_ : self.ray_visibility_)[walk_index(frame)];
    }
    [[nodiscard]] Pipeline& lighting_pipeline(FramePlan const& plan, unsigned mask);
    [[nodiscard]] std::string stage_shader(Pipeline& pipeline) {
        return entries_.at(std::addressof(pipeline)).recipe.shader.filename().string();
    }
    [[nodiscard]] std::string lighting_shader(FramePlan const& plan);
    [[nodiscard]] Pipeline& path_pipeline(FramePlan const& plan, bool instrumented);
    Pipeline            receiver_lights_pipeline_;
    LayoutSet<Pipeline> visibility_local_masks_, projected_local_masks_;
    [[nodiscard]] Pipeline& local_mask_pipeline(FramePlan const& plan);
    Pipeline secondary_probes_, secondary_rays_;
    Pipeline ray_reflection_counters_, ray_ao_counters_;
    Pipeline ray_visibility_counters_, projected_ray_visibility_counters_;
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

    PathWave                                       wave_;
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> path_dispatch_;
    bool wavefront(FramePlan const& plan, bool instrumented) const;
    Signature                                      path_root_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>    root_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature>    ray_diagnostic_root_;
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> identity_draws_;
    struct PathKernels {
        Pipeline optical, opaque, thin, light_selection;
    };
    Pipeline               opaque_compressed_without_mesh_proposals_;
    LayoutSet<PathKernels> paths_;
    PathKernels            instrumented_paths_;
    LayoutSet<PathKernels> inspected_paths_;
    Pipeline               inspected_without_mesh_;
    PathWave::Shading      inspected_shading_;
    PathWave::Shading& path_shading(FramePlan const& plan);
    using LightingSet = std::array<Pipeline, 8>;
    template <class T> struct LightingKernels {
        std::array<T, 8> general, no_local_rays;
        [[nodiscard]] auto& select(this auto& self, bool trace) { return trace ? self.general : self.no_local_rays; }
    };
    struct PrimaryMaterials {
        LightingKernels<Pipeline> primary_lighting;
        LayoutSet<Pipeline>       primary_lighting_inline;
        LightingKernels<Pipeline> lighting, projected;
        Pipeline                  compact, projected_compact, resolve, software_primary;
        std::array<Pipeline, 16>  guides;
    };
    PrimaryMaterials regular_, comparison_;
    [[nodiscard]] PrimaryMaterials& primary_materials(FramePlan const& plan);
    [[nodiscard]] Pipeline& primary_surface(FramePlan const& plan);
    LightingKernels<Variants> tail_lighting_;
    Variants                  surface_pipeline_, shared_surface_pipeline_, material_pipeline_;
    [[nodiscard]] static PrimitivePipelines tail(Variants const& variants) { return {variants[0].Get(), variants[1].Get(), nullptr}; }
    Pipeline                                    screen_diffuse_composition_pipeline_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> shadow_pipeline_, local_shadow_pipeline_, preview_pipeline_, outline_pipeline_,
        overlay_pipeline_, occlusion_pipeline_, reflections_pipeline_, sky_pipeline_, transmittance_pipeline_,
        multiple_scattering_pipeline_, sky_radiance_pipeline_, sky_filter_pipeline_, temporal_pipeline_, probe_pipeline_,
        composition_pipeline_, path_denoise_pipeline_, primary_material_pipeline_, blended_refraction_depth_pipeline_,
        visibility_identity_pipeline_, visibility_depth_pipeline_, visibility_resolve_shared_pipeline_;
    Pipeline                                resolved_lighting_, visibility_material_;
    std::array<Variants, techniques.size()> tail_visibility_;
    Pipeline                                receiver_ray_visibility_, projected_map_visibility_;
    Pipeline    receiver_primary_visibility_pipeline_, resolved_map_visibility_, receiver_resolved_map_visibility_;
    LightingSet receiver_visibility_lighting_;
    Pipeline    projected_resolved_lighting_;
};
} // namespace tajs::renderer
