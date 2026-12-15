#include "engine/renderer/diagnostics/gpu_detail.h"
#include "engine/renderer/frame/gpu_atmosphere.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

namespace tajs::renderer {
using namespace frame_layout;
using graphics::Device;
namespace {
constexpr auto     sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
constexpr auto     target = D3D12_RESOURCE_STATE_RENDER_TARGET;
constexpr unsigned width = 512;
constexpr unsigned height = 256;
constexpr unsigned filter_height = 64;
struct Layer {
    unsigned       w;
    unsigned       h;
    wchar_t const* name;
};
constexpr std::array<Layer, 4> layers{{{256, 64, L"Atmosphere transmittance"},
                                       {32, 32, L"Atmosphere multiple scattering"},
                                       {width, height, L"Live sky radiance"},
                                       {width, height + filter_height, L"Sky and filtered lighting"}}};
bool same_medium(scene::ProceduralSkyParameters const& a, scene::ProceduralSkyParameters const& b) {
    return a.rayleigh_density == b.rayleigh_density && a.mie_density == b.mie_density && a.ozone_density == b.ozone_density &&
           a.ground_albedo == b.ground_albedo && a.multiple_scattering == b.multiple_scattering;
}
bool continuous_playback(scene::CelestialSky const& previous, scene::CelestialSky const& current) {
    double const delta = current.elapsed_hours - previous.elapsed_hours;
    if (!current.clock.playing || delta <= 0.0 || delta >= 0.05)
        return false;
    // The calendar may roll over. Every non-time input must stay fixed.
    auto expected = previous.clock;
    expected.date = current.clock.date;
    expected.hours = current.clock.hours;
    return current.clock == expected;
}

bool same_recipe(scene::EvaluatedEnvironment const& a, scene::EvaluatedEnvironment const& b) {
    auto recipe = *a.sky;
    recipe.star_strength = b.sky->star_strength; // camera-only
    return recipe == *b.sky && a.world_to_environment == b.world_to_environment && a.yaw_degrees == b.yaw_degrees;
}
}

void GpuAtmosphere::prepare(Device& graphics, Heap const& rtvs, Heap const& srvs) {
    auto& device = graphics.native();
    for (unsigned i = 0; i < targets_.size(); ++i) {
        if (targets_[i])
            continue;
        auto const& layer = layers[i];
        targets_[i] = graphics::create_texture_2d(device, layer.w, layer.h, scene_color_format, D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET,
                                                  sampled, nullptr, layer.name, graphics::MemorySubsystem::IndirectLighting);
        device.CreateRenderTargetView(targets_[i].Get(), nullptr, rtvs.cpu(atmosphere_rtv + i));
        if (i < 3)
            shader_view(device, *targets_[i].Get(), scene_color_format, srvs.cpu(atmosphere_srv + i));
    }
    // Use the ordinary environment binding, including on Tier 1 hardware.
    shader_view(device, *targets_[3].Get(), scene_color_format, srvs.cpu(environment_srv));
}

bool GpuAtmosphere::current(scene::EvaluatedEnvironment const& environment) const {
    return !interrupted_->load() && last_ && environment.sky && same_recipe(*last_, environment) &&
           last_->celestial == environment.celestial && age_ == 0;
}

void GpuAtmosphere::record(Device& device, ID3D12GraphicsCommandList& list, Heap const& rtvs, Heap const& srvs,
                           scene::EvaluatedEnvironment const& environment, bool interactive, Pipelines pipelines) {
    // Queue order permits reuse before retirement. A canceled list never
    // wrote its products, so the next recording must rebuild them.
    if (interrupted_->exchange(false))
        last_.reset();
    device.observe_recording([flag = interrupted_](auto const& submission) {
        if (!submission.complete() || submission.error != graphics::SubmissionError::None)
            flag->store(true);
    });
    auto const draw = [&](unsigned i, ID3D12PipelineState* pipeline, unsigned offset = 0) {
        constexpr char const* names[]{"Transmittance", "Multiple scattering", "Sky radiance", "Environment filtering"};
        auto const            detail = gpu_detail(list, names[i]);
        auto&                 texture = *targets_[i].Get();
        Device::transition(list, texture, sampled, target);
        viewport(list, layers[i].w, layers[i].h - offset, 0, offset);
        auto const rtv = rtvs.cpu(atmosphere_rtv + i);
        list.OMSetRenderTargets(1, &rtv, FALSE, nullptr);
        list.SetPipelineState(pipeline);
        list.DrawInstanced(3, 1, 0, 0);
        list.OMSetRenderTargets(0, nullptr, FALSE, nullptr);
        Device::transition(list, texture, target, sampled);
    };
    bool const rebuild = !last_ || !same_medium(*last_->sky, *environment.sky);
    if (rebuild)
        draw(0, pipelines.transmittance);
    list.SetGraphicsRootDescriptorTable(1, srvs.gpu(atmosphere_srv));
    if (rebuild && environment.sky->multiple_scattering)
        draw(1, pipelines.scattering);
    list.SetGraphicsRootDescriptorTable(3, srvs.gpu(atmosphere_srv + 1));
    draw(2, pipelines.radiance);

    // Pack the full resolution sky above four convolved lobes. Serial queue
    // order makes the complete product visible before any transport pass.
    auto& raw = *targets_[2].Get();
    auto& atlas = *targets_[3].Get();
    Device::transition(list, raw, sampled, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Device::transition(list, atlas, sampled, D3D12_RESOURCE_STATE_COPY_DEST);
    D3D12_TEXTURE_COPY_LOCATION src{.pResource = &raw, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
    D3D12_TEXTURE_COPY_LOCATION dst{.pResource = &atlas, .Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX, .SubresourceIndex = 0};
    {
        auto const detail = gpu_detail(list, "Sky atlas copy");
        list.CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
    }
    Device::transition(list, raw, D3D12_RESOURCE_STATE_COPY_SOURCE, sampled);
    Device::transition(list, atlas, D3D12_RESOURCE_STATE_COPY_DEST, sampled);
    // Only continuous interactive playback may reuse the filtered strip.
    // Always converge on an unchanged frame, a discontinuity or a capture.
    bool const reuse = interactive && age_ < 3 && last_ && same_recipe(*last_, environment) && environment.celestial && last_->celestial &&
                       continuous_playback(*last_->celestial, *environment.celestial);
    if (!reuse) {
        list.SetGraphicsRootDescriptorTable(1, srvs.gpu(atmosphere_srv + 2));
        draw(3, pipelines.filter, height);
    }
    age_ = reuse ? age_ + 1 : 0;
    last_ = environment;
}
} // namespace tajs::renderer
