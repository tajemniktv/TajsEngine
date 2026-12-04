#pragma once

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/diagnostics/gpu_timestamps.h"
#include "engine/renderer/geometry/scene.h"

#include <array>

namespace tajs::renderer {

enum class Technique { Hard, Filtered, Soft };
enum class Output { ShadowMap, Visibility, Lighting, Occlusion };

struct FrameOptions {
    Technique technique = Technique::Hard;
    Output output = Output::Lighting;
    bool ambient_occlusion = true;
};

struct PassTimings {
    // Shadow depth, visibility, AO, lighting, and display preview in command-list order.
    std::array<double, 5> milliseconds{};
};

struct ShadowTechnique {
    const wchar_t *label;
    const wchar_t *file_stem;
    const char *shader_file;
};

inline constexpr std::array techniques{
    ShadowTechnique{L"Hard shadows", L"hard", "HardVisibility.dxil"},
    ShadowTechnique{L"Filtered shadows", L"filtered", "FilteredVisibility.dxil"},
    ShadowTechnique{L"Contact-hardening shadows", L"soft", "SoftVisibility.dxil"}
};

struct PassOutput {
    const wchar_t *label;
    const wchar_t *file_stem;
    unsigned preview_mode;
};

inline constexpr std::array outputs{
    PassOutput{L"Light depth \u2192 Shadow map", L"shadow-map", 1},
    PassOutput{L"Shadow map \u2192 Visibility mask", L"visibility", 1},
    PassOutput{L"Visibility and occlusion \u2192 Final lighting", L"lighting", 0},
    PassOutput{L"Camera depth \u2192 Ambient occlusion", L"occlusion", 1}
};

class Renderer {
public:
    Renderer(graphics::Device &graphics, const std::filesystem::path &assets);

    void set_scene(const Scene &scene);
    void resize(unsigned width, unsigned height);
    void draw(const Camera &camera, FrameOptions options, const Bounds *selection = nullptr);
    std::vector<std::uint8_t> capture();
    const PassTimings &timings() const { return timings_; }

private:
    void make_pipelines(const std::filesystem::path &assets);
    void make_shadow_map();
    void draw_shadow_map(ID3D12GraphicsCommandList &list);
    void draw_visibility(ID3D12GraphicsCommandList &list, Technique technique);
    void draw_occlusion(ID3D12GraphicsCommandList &list, const DirectX::XMMATRIX &projection);
    void draw_lighting(ID3D12GraphicsCommandList &list, bool ambient_occlusion);
    void draw_preview(ID3D12GraphicsCommandList &list, Output output, const Bounds *selection);

    graphics::Device &graphics_;
    PassTimings timings_;
    graphics::GpuTimestamps timestamps_;
    graphics::DescriptorHeap rtvs_, dsvs_, srvs_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> shadow_pipeline_, lighting_pipeline_, preview_pipeline_,
                                                outline_pipeline_, occlusion_pipeline_;
    std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, techniques.size()> visibility_pipelines_;
    Microsoft::WRL::ComPtr<ID3D12Resource> vertices_, indices_, shadow_, view_depth_, visibility_, lighting_,
                                          occlusion_, preview_;
    DirectX::XMFLOAT4X4 light_view_projection_{};
    DirectX::XMFLOAT4 direction_to_light_{};
    unsigned vertex_count_ = 0;
    unsigned index_count_ = 0;
    unsigned width_ = 0;
    unsigned height_ = 0;
};

} // namespace tajs::renderer
