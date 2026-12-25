#include "tests/support/graphics.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"
#include "engine/ui/d3d12_compositor.h"
#include "engine/ui/tajs_ui.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <stdexcept>

namespace {
using namespace tajs;
constexpr unsigned width = 96, height = 80;

using tajs::test::require;

void verify(std::filesystem::path const& shaders) {
    graphics::Device                                      device(graphics::ValidationMode::Api);
    ui::D3D12Compositor                                   compositor(device, shaders);
    graphics::DescriptorHeap                              rtvs(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 6);
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 6> targets;
    constexpr D3D12_CLEAR_VALUE clears[]{{.Format = graphics::Device::color_format, .Color = {1.F, .2F, .1F, 1.F}},
                                         {.Format = graphics::Device::color_format, .Color = {0.F, .25F, 0.F, .5F}},
                                         {.Format = graphics::Device::color_format, .Color = {.5F, .35F, .05F, 1.F}},
                                         {.Format = graphics::Device::color_format, .Color = {0, 0, 0, 1}},
                                         {.Format = graphics::Device::color_format, .Color = {0, 0, 0, 1}},
                                         {.Format = graphics::Device::color_format, .Color = {0, 0, 0, 0}}};
    for (unsigned index = 0; index < targets.size(); ++index) {
        targets[index] = graphics::create_texture_2d(device.native(), width, height, graphics::Device::color_format,
                                                     D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET, D3D12_RESOURCE_STATE_RENDER_TARGET,
                                                     &clears[index], L"UI composition test");
        device.native().CreateRenderTargetView(targets[index].Get(), nullptr, rtvs.cpu(index));
    }
    auto&           initialize = device.begin();
    constexpr float scene_color[]{1.F, .2F, .1F, 1.F};
    constexpr float overlay_color[]{0.F, .25F, 0.F, .5F};
    constexpr float preview_color[]{.5F, .35F, .05F, 1.F};
    initialize.ClearRenderTargetView(rtvs.cpu(0), scene_color, 0, nullptr);
    initialize.ClearRenderTargetView(rtvs.cpu(1), overlay_color, 0, nullptr);
    initialize.ClearRenderTargetView(rtvs.cpu(2), preview_color, 0, nullptr);
    for (unsigned index = 0; index < 3; ++index) {
        graphics::Device::transition(initialize, *targets[index].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                                     D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    ui::DrawList draw;
    draw.rectangle({0, 0, width, height}, {.r = .15F, .g = .2F, .b = .25F, .a = 1});
    draw.image({20, 18, 54, 44}, 1, {.x = 0, .y = 0, .width = 1, .height = 1}, {.r = 1, .g = 1, .b = 1, .a = 1}, 8.F);
    draw.rectangle({32, 32, 14, 12}, {.r = 1, .g = 1, .b = 1, .a = .6F});
    ui::RoleOverride const fg_override{.em_dip = 10.F};
    auto const             fg_style = ui::resolve_text_style(ui::TextRole::Caption, {}, nullptr, &fg_override);
    draw.text({26, 48, 32, 14}, L"FG", fg_style, {.r = .9F, .g = .9F, .b = 1, .a = 1});
    std::array const original{ui::ImageBinding{.id = 1, .resource = targets[2].Get(), .format = graphics::Device::color_format}};
    compositor.record(initialize, rtvs.cpu(3), width, height, 1.F, draw, original);
    device.submit(true);

    // Both records share a command submission. Reusing either vertex storage or
    // descriptors would overwrite the first pass before the GPU consumes it.
    auto&            split = device.begin();
    std::array const scene{ui::ImageBinding{.id = 1, .resource = targets[0].Get(), .format = graphics::Device::color_format}};
    std::array const overlay{
        ui::ImageBinding{.id = 1, .resource = targets[1].Get(), .format = graphics::Device::color_format, .premultiplied = true}};
    compositor.record(split, rtvs.cpu(4), width, height, 1.F, draw, scene, {.layer = ui::CompositionLayer::Scene, .scene_texture = 1});
    compositor.record(split, rtvs.cpu(5), width, height, 1.F, draw, overlay, {.layer = ui::CompositionLayer::Overlay, .scene_texture = 1});
    device.submit(true);
    auto const complete = device.read_rgba(*targets[3].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto const background = device.read_rgba(*targets[4].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto const foreground = device.read_rgba(*targets[5].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto const hole = (25U + 28U * width) * 4U;
    require(foreground[(20U + 18U * width) * 4U + 3U] == 255,
            "The rounded viewport corners must retain the opaque canvas outside image coverage.");
    require(foreground[hole + 3] >= 127 && foreground[hole + 3] <= 128,
            "The viewport must remove earlier opaque canvas paint before the premultiplied overlay is drawn.");
    require(foreground[hole + 1] >= 63 && foreground[hole + 1] <= 64,
            "The overlay RGB is already premultiplied and must not be multiplied by alpha twice.");
    unsigned maximum_error = 0;
    for (std::size_t pixel = 0; pixel < complete.size(); pixel += 4) {
        float const alpha = static_cast<float>(foreground[pixel + 3]) / 255.F;
        for (unsigned channel = 0; channel < 3; ++channel) {
            auto const composed = std::lround(static_cast<float>(foreground[pixel + channel]) +
                                              static_cast<float>(background[pixel + channel]) * (1.F - alpha));
            auto const error = static_cast<unsigned>(std::abs(composed - static_cast<long>(complete[pixel + channel])));
            maximum_error = std::max(maximum_error, error);
        }
    }
    require(maximum_error <= 2, "Separately composited scene and UI must match ordinary editor composition within RGBA8 quantization.");

    // Independent text-visible region check: verify glyphs actually rendered inside the FG text box.
    unsigned lit_text_pixels = 0;
    for (unsigned y = 48; y < 62; ++y) {
        for (unsigned x = 26; x < 58; ++x) {
            auto const p = (x + y * width) * 4U;
            if (complete[p + 2] > 120U) {
                ++lit_text_pixels;
            }
        }
    }
    require(lit_text_pixels >= 8U, "Text rendering must produce visible glyph coverage inside the text bounds.");

    // Two distinct styles in one draw list + forced small page budget eviction across style A/B/A and DPI changes.
    compositor.set_atlas_page_budget(2U);
    auto const style_a = ui::resolve_text_style(ui::TextRole::Control);
    auto const style_b = ui::resolve_text_style(ui::TextRole::Title);
    auto const render_two_styles = [&](ui::StyleRef const& primary, ui::StyleRef const& secondary, float dpi, std::wstring_view text) {
        ui::DrawList list;
        list.rectangle({0, 0, width, height}, {.r = .05F, .g = .05F, .b = .08F, .a = 1.F});
        list.text({4, 6, 88, 28}, text, primary, {.r = 1.F, .g = 1.F, .b = 1.F, .a = 1.F});
        list.text({4, 38, 88, 34}, text, secondary, {.r = .8F, .g = .95F, .b = 1.F, .a = 1.F});
        auto& cmd = device.begin();
        compositor.record(cmd, rtvs.cpu(3), width, height, dpi, list, {});
        device.submit(true);
        return device.read_rgba(*targets[3].Get(), D3D12_RESOURCE_STATE_RENDER_TARGET);
    };
    auto const count_lit = [](std::vector<std::uint8_t> const& rgba) {
        unsigned lit = 0;
        for (std::size_t i = 0; i < rgba.size(); i += 4U) {
            if (rgba[i] > 60U || rgba[i + 1] > 60U || rgba[i + 2] > 60U) {
                ++lit;
            }
        }
        return lit;
    };
    auto const pass_a1 = render_two_styles(style_a, style_b, 1.0F, L"Abc 123");
    require(count_lit(pass_a1) >= 20U, "Two styles in one draw list must both render glyphs.");
    for (int step = 0; step < 6; ++step) {
        float const scale = 0.85F + 0.1F * static_cast<float>(step);
        auto const  preview_style = ui::resolve_text_style(ui::TextRole::Title, {.text_scale = scale});
        auto const  preview_rgba = render_two_styles(preview_style, style_b, step % 2 == 0 ? 1.25F : 2.0F, L"Preview 987");
        require(count_lit(preview_rgba) >= 15U, "Repeated slider preview must keep rendering glyphs without silent omission.");
    }
    auto const pass_a2 = render_two_styles(style_a, style_b, 1.0F, L"Abc 123");
    require(pass_a1 == pass_a2, "Returning to style A after preview/eviction and DPI shifts must reproduce identical output.");
    require(compositor.stats().atlas_pages <= 512U, "Atlas page count must stay bounded within the descriptor budget.");
    device.wait_idle();
}
} // namespace

TEST(UiCompositionGpu, Contracts) {
    verify(std::filesystem::path(tajs::test::shader_assets()));
    std::cout << "Scene/UI split, transparent viewport and premultiplied overlay composition passed.\n";
}
