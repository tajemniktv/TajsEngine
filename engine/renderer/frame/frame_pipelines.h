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
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace tajs::graphics {
class Device;
}

namespace tajs::renderer {
struct FramePlan;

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
    void run(std::stop_token stop);

    std::mutex                  mutex_;
    std::condition_variable_any ready_;
    std::deque<Job>             queue_;
    std::jthread                worker_;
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
    PipelinePreparation poll(FramePipelineWorker* worker, bool wait, char const* operation, Build build, Publish publish) {
        using State = PipelinePreparation::State;
        if (!failure_.empty())
            return {State::Failed, failure_};
        try {
            if (!pending_.valid() && !wait) {
                cancel_ = std::stop_source{};
                auto                          token = cancel_.get_token();
                std::packaged_task<Product()> task([build = std::move(build), token]() mutable { return build(token); });
                pending_ = task.get_future();
                worker->enqueue(token, std::move(task));
            }
            if (!wait && pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return {State::Pending, operation};
            publish(pending_.valid() ? pending_.get() : build({}));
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
    FramePipelines(graphics::Device& graphics, std::filesystem::path const& assets, unsigned material_capacity,
                   graphics::DescriptorHeap const& material_samplers, FramePipelineWorker* worker);

private:
    friend class Renderer;

    [[nodiscard]] PrimitivePipelines geometry(ID3D12PipelineState* triangles) const;
    PipelinePreparation prepare(FramePlan const& plan, bool nontriangles, bool refractive, bool blended, bool ray_counters, bool wait);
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
    };
    struct Compiled {
        Pipeline                primary;
        std::array<Pipeline, 2> variants;
    };
    struct Entry {
        Recipe                recipe;
        PipelineJob<Compiled> job;
    };
    struct RayDiagnostics {
        Signature root;
        Pipeline  optical, opaque, thin;
    };
    static Compiled compile(Recipe const& recipe, ID3D12Device& device, std::stop_token cancel);
    static RayDiagnostics compile_ray_diagnostics(ID3D12Device& device, std::vector<std::byte> const& root_bytes,
                                                  D3D12_GRAPHICS_PIPELINE_STATE_DESC description, std::filesystem::path const& directory,
                                                  std::string const& material_suffix, std::stop_token cancel);
    PipelinePreparation prepare_ray_diagnostics(bool wait);

    NativeDevice                                                                               device_;
    FramePipelineWorker*                                                                       worker_;
    std::map<Pipeline*, Entry>                                                                 entries_;
    PipelineJob<RayDiagnostics>                                                                ray_job_;
    std::filesystem::path                                                                      shader_directory_;
    std::string                                                                                material_shader_suffix_;
    std::vector<std::byte>                                                                     root_signature_bytes_;
    D3D12_GRAPHICS_PIPELINE_STATE_DESC                                                         ray_diagnostic_template_{};
    std::map<ID3D12PipelineState*, std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, 2>> topology_pipelines_;

    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> ray_diagnostic_root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> path_counter_pipeline_, path_opaque_counter_pipeline_, path_thin_counter_pipeline_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> shadow_pipeline_, local_shadow_pipeline_, lighting_pipeline_, preview_pipeline_,
        outline_pipeline_, overlay_pipeline_, occlusion_pipeline_, ray_ao_pipeline_, surface_pipeline_, reflections_pipeline_,
        material_pipeline_, sky_pipeline_, path_pipeline_, path_opaque_pipeline_, path_thin_pipeline_, hybrid_reflections_pipeline_,
        ray_reflections_pipeline_, temporal_pipeline_, probe_pipeline_, composition_pipeline_, view_layer_pipeline_,
        refractive_layer_pipeline_, path_denoise_pipeline_, shared_surface_pipeline_, software_primary_pipeline_,
        primary_lighting_pipeline_, primary_visibility_pipeline_, primary_material_pipeline_, blended_refraction_depth_pipeline_,
        blended_refraction_pipeline_, visibility_identity_pipeline_, visibility_depth_pipeline_, visibility_resolve_pipeline_,
        visibility_resolve_shared_pipeline_, visibility_lighting_pipeline_, surface_prepassed_pipeline_, shared_surface_prepassed_pipeline_;
    std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, techniques.size()> visibility_pipelines_;
};
} // namespace tajs::renderer
