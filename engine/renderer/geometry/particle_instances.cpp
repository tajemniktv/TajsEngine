#include "engine/renderer/geometry/particle_instances.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/diagnostics/device_removed.h"
#include "engine/graphics/diagnostics/gpu_timestamps.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/memory/admission.h"
#include "engine/graphics/shaders/bytecode.h"
#include "engine/renderer/geometry/render_resources.h"
#include "engine/renderer/visibility/indirect_draws.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace tajs::renderer {
namespace {
using graphics::Device;
using graphics::check;
using Microsoft::WRL::ComPtr;

struct Parameters {
    unsigned          count, stride, low, high;
    unsigned          seed, shadows;
    float             fraction, rate;
    float             radius, width, wind_x, wind_z;
    float             scatter, rise, gravity;
    unsigned          geometry;
    DirectX::XMFLOAT3 minimum;
    int               shift;
    DirectX::XMFLOAT3 maximum;
    unsigned          previous;
};
static_assert(sizeof(Parameters) == 96 && offsetof(Parameters, minimum) == 64 && offsetof(Parameters, previous) == 92);
static_assert(sizeof(CullingBounds) == 32 && offsetof(CullingBounds, casts_shadows) == 24);
static_assert(offsetof(InstanceData, normal_axes) == 36 && offsetof(InstanceData, origin) == 72 &&
              offsetof(InstanceData, color_opacity) == 88 && sizeof(InstanceData) % 4 == 0);
static_assert(sizeof(GpuSurfaceInstance) == 84 && offsetof(GpuSurfaceInstance, geometry_offset) == 76 &&
              offsetof(GpuSurfaceInstance, ray_source) == 80);
constexpr unsigned words = sizeof(Parameters) / sizeof(unsigned);
constexpr auto     write = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
constexpr auto     read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;

struct Submission {
    ComPtr<ID3D12RootSignature>              root;
    ComPtr<ID3D12PipelineState>              pipeline;
    ComPtr<ID3D12Resource>                   prototype;
    std::shared_ptr<ParticleInstances const> generation;
    std::shared_ptr<ParticleInstances const> previous{};
    ComPtr<ID3D12Resource>                   output{};
};
} // namespace

void ParticleInstances::publish_to_graphics(Device& device) const {
    if (compute_fence && !dependency_enqueued) {
        device.enqueue_wait(*compute_fence.Get(), submission);
        dependency_enqueued = true;
    }
}

ParticleInstanceBuilder::~ParticleInstanceBuilder() {
    if (compute_) {
        try {
            compute_->wait_idle();
        } catch (...) {
            // The queue destructor marks outstanding diagnostics lost on device removal.
        }
    }
}

std::optional<double> ParticleInstances::elapsed(Device& device) const {
    // Diagnostic only. Never wait for this value or map a placement buffer.
    if (!timer)
        return {};
    if (compute_fence) {
        auto const completed = compute_fence->GetCompletedValue();
        if (completed == UINT64_MAX)
            graphics::check_device_removed(device.native(), "Read particle compute completion");
        if (completed < submission)
            return {};
    } else if (!device.submission_complete(submission))
        return {};
    std::array<double, 1> ms{};
    std::array<bool, 1>   ready{};
    timer->read(ms, ready);
    if (!ready[0])
        return {};
    return ms[0];
}

ParticleInstanceBuilder& RenderResources::particle_builder(std::filesystem::path const& shaders) {
    auto& builder = particle_builders_[shaders];
    if (!builder)
        builder = std::make_shared<ParticleInstanceBuilder>(device_, shaders);
    return *builder;
}

ParticleInstanceBuilder::ParticleInstanceBuilder(Device& device, std::filesystem::path const& shaders) : device_(device) {
    D3D12_ROOT_PARAMETER bindings[5]{};
    for (unsigned index = 0; index < 4U; ++index) {
        bindings[index].ParameterType = index < 2U ? D3D12_ROOT_PARAMETER_TYPE_SRV : D3D12_ROOT_PARAMETER_TYPE_UAV;
        bindings[index].Descriptor.ShaderRegister = index % 2U;
    }
    bindings[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    bindings[4].Constants.Num32BitValues = words;
    D3D12_ROOT_SIGNATURE_DESC desc{};
    desc.NumParameters = 5U;
    desc.pParameters = bindings;
    ComPtr<ID3DBlob> serialized, errors;
    check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors), "Serialize particle signature");
    check(device.native().CreateRootSignature(0U, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root_)),
          "Create particle signature");
    auto pipeline = [&](char const* filename, ComPtr<ID3D12PipelineState>& destination) {
        auto const                        shader = graphics::load_shader(shaders / filename);
        D3D12_COMPUTE_PIPELINE_STATE_DESC description{};
        description.pRootSignature = root_.Get();
        description.CS = {shader.data(), shader.size()};
        check(device.native().CreateComputePipelineState(&description, IID_PPV_ARGS(&destination)), "Create particle pipeline");
    };
    pipeline("GenerateParticleInstances.dxil", generate_);
    pipeline("ParticleSurfaceHistory.dxil", history_);
}

std::shared_ptr<ParticleInstances const> ParticleInstanceBuilder::generate(std::shared_ptr<scene::ParticleBatch const> batch,
                                                                           InstanceData const& prototype, ParticleInstanceStatus& status,
                                                                           std::uint64_t* remaining, bool defer_dependency) {
    if (!batch || !batch->count || batch->count > scene::particle_emitter_limit || !batch->prototype.mesh || !batch->emitter.rate)
        throw std::invalid_argument("Invalid GPU particle batch.");
    std::erase_if(active_, [](auto const& weak) { return weak.expired(); });
    status = {
        .route = ParticleRoute::Gpu, .count = batch->count, .storage_bytes = batch->count * (sizeof(InstanceData) + sizeof(CullingBounds))};
    for (auto const& weak : active_) {
        // Texture slot mappings can differ between views. Reuse only the
        // exact same packed material template.
        if (auto live = weak.lock(); live && live->source == batch && std::memcmp(&live->prototype, &prototype, sizeof(prototype)) == 0) {
            status.async_compute = live->compute_fence != nullptr;
            if (!defer_dependency)
                live->publish_to_graphics(device_);
            return live;
        }
    }
    auto generation = std::make_shared<ParticleInstances>();
    generation->source = batch;
    generation->prototype = prototype;
    auto budget = device_.optional_growth_limit();
    auto buffer = [&](std::size_t stride, wchar_t const* name) {
        auto desc = graphics::buffer_description(batch->count * stride, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
        return graphics::create_optional_resource(device_, desc, D3D12_RESOURCE_STATE_COMMON, name, graphics::MemorySubsystem::Scene,
                                                  nullptr, nullptr, remaining ? remaining : &budget);
    };
    generation->instances = buffer(sizeof(InstanceData), L"Particle placements");
    if (!generation->instances)
        return {};
    generation->bounds = buffer(sizeof(CullingBounds), L"Particle culling bounds");
    if (!generation->bounds)
        return {};
    auto const staging = device_.upload(std::as_bytes(std::span(&prototype, 1U)));
    auto       owner = std::make_shared<Submission>(Submission{root_, generate_, staging, generation});

    auto const&      e = batch->emitter;
    auto const&      mesh = *batch->prototype.mesh;
    Parameters const parameters{batch->count,
                                sizeof(InstanceData),
                                static_cast<unsigned>(batch->newest),
                                static_cast<unsigned>(batch->newest >> 32U),
                                e.seed,
                                batch->prototype.casts_shadows ? 1U : 0U,
                                static_cast<float>(batch->fraction),
                                static_cast<float>(e.rate),
                                e.radius_m,
                                e.width_m,
                                e.wind_x_mps,
                                e.wind_z_mps,
                                e.scatter_mps,
                                e.rise_mps,
                                e.gravity_mps2,
                                0U,
                                mesh.min,
                                0,
                                mesh.max,
                                0U};
    // Inputs are immutable upload memory. Both outputs are fresh and owned
    // by this generation. Neither resource depends on a previous graphics submission.
    if (!compute_ && !compute_unavailable_ && device_.capabilities().enhanced_barriers) {
        try {
            compute_ = std::make_unique<graphics::CommandQueue>(device_.native(), D3D12_COMMAND_LIST_TYPE_COMPUTE);
        } catch (std::runtime_error const&) {
            graphics::check_device_removed(device_.native(), "Create particle compute queue");
            compute_unavailable_ = true;
        }
    }
    // Fall back to the existing direct stream when all compute slots are in flight.
    auto* async = compute_ ? compute_->try_begin() : nullptr;
    auto& list = async ? *async : device_.begin();
    try {
        if (async)
            compute_->retain_recording_owner(owner);
        else
            device_.retain_recording_owner(owner);
        if (graphics::graphics_diagnostics_options().gpu_timestamps) {
            auto const frequency = async ? compute_->timestamp_frequency() : device_.timestamp_frequency();
            if (frequency)
                generation->timer = std::make_shared<graphics::GpuTimestamps>(device_.native(), frequency, 1U);
        }
        if (generation->timer)
            generation->timer->stamp(list, 0);
        Device::transition(list, *generation->instances.Get(), D3D12_RESOURCE_STATE_COMMON, write);
        Device::transition(list, *generation->bounds.Get(), D3D12_RESOURCE_STATE_COMMON, write);
        list.SetComputeRootSignature(root_.Get());
        list.SetPipelineState(generate_.Get());
        list.SetComputeRootShaderResourceView(0, staging->GetGPUVirtualAddress());
        list.SetComputeRootUnorderedAccessView(2, generation->instances->GetGPUVirtualAddress());
        list.SetComputeRootUnorderedAccessView(3, generation->bounds->GetGPUVirtualAddress());
        list.SetComputeRoot32BitConstants(4, words, &parameters, 0);
        list.Dispatch((batch->count + 63U) / 64U, 1U, 1U);
        Device::transition(list, *generation->instances.Get(), write,
                           async ? D3D12_RESOURCE_STATE_COMMON
                                 : read | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER);
        Device::transition(list, *generation->bounds.Get(), write, async ? D3D12_RESOURCE_STATE_COMMON : read);
        if (generation->timer) {
            generation->timer->stamp(list, 1);
            generation->timer->resolve(list);
        }
    } catch (...) {
        if (async)
            compute_->cancel_recording();
        else
            device_.cancel_recording();
        throw;
    }
    if (async) {
        compute_->execute();
        compute_->retire(false);
        generation->compute_fence = &compute_->native_fence();
        generation->submission = compute_->last_submission();
        status.async_compute = true;
        if (!defer_dependency)
            generation->publish_to_graphics(device_);
    } else {
        device_.submit(false);
        generation->submission = device_.last_submission();
    }
    active_.push_back(generation);
    status.generated = true;
    status.uploaded_bytes = sizeof(prototype) + sizeof(parameters);
    return generation;
}

void ParticleInstanceBuilder::history(std::shared_ptr<ParticleInstances const> current, std::shared_ptr<ParticleInstances const> previous,
                                      ID3D12Resource& output, unsigned geometry_offset) const {
    if (!current || output.GetDesc().Dimension != D3D12_RESOURCE_DIMENSION_BUFFER ||
        output.GetDesc().Width < current->source->count * sizeof(GpuSurfaceInstance))
        throw std::invalid_argument("Particle history needs a destination for every current placement.");
    auto const& batch = *current->source;
    Parameters  parameters{};
    parameters.count = batch.count;
    parameters.stride = sizeof(InstanceData);
    parameters.low = static_cast<unsigned>(batch.prototype.id);
    parameters.high = static_cast<unsigned>(batch.prototype.id >> 32U);
    parameters.geometry = geometry_offset;
    if (previous && batch.prototype.id && previous->source->prototype.id == batch.prototype.id &&
        previous->source->prototype.mesh == batch.prototype.mesh && previous->source->emitter.seed == batch.emitter.seed) {
        auto const head = previous->source->newest;
        if (std::max(head, batch.newest) - std::min(head, batch.newest) < scene::particle_emitter_limit) {
            parameters.shift = head >= batch.newest ? static_cast<int>(head - batch.newest) : -static_cast<int>(batch.newest - head);
            parameters.previous = previous->source->count;
        }
    }
    if (!parameters.previous)
        previous = current;
    auto& list = device_.recording_list();
    // Both generations and the history pipeline must survive the same fence.
    device_.retain_recording_owner(std::make_shared<Submission>(Submission{root_, history_, {}, current, previous, &output}));
    list.SetComputeRootSignature(root_.Get());
    list.SetPipelineState(history_.Get());
    list.SetComputeRootShaderResourceView(0, current->instances->GetGPUVirtualAddress());
    list.SetComputeRootShaderResourceView(1, previous->instances->GetGPUVirtualAddress());
    list.SetComputeRootUnorderedAccessView(2, output.GetGPUVirtualAddress());
    list.SetComputeRoot32BitConstants(4, words, &parameters, 0);
    list.Dispatch((batch.count + 63U) / 64U, 1U, 1U);
}
} // namespace tajs::renderer
