#pragma once

#include "engine/graphics/d3d12/device.h"
#include "engine/renderer/geometry/scene.h"

#include <array>

namespace tajs::renderer {

enum class Technique { Hard, Filtered };
enum class Output { ShadowMap, Visibility, Lighting };

struct ShadowTechnique {
    const wchar_t *label;
    const wchar_t *file_stem;
    const char *shader_entry;
};

inline constexpr std::array techniques{
    ShadowTechnique{L"Hard shadows", L"hard", "HardVisibility"},
    ShadowTechnique{L"Filtered shadows", L"filtered", "FilteredVisibility"}
};

struct PassOutput {
    const wchar_t *label;
    const wchar_t *file_stem;
    unsigned preview_mode;
};

inline constexpr std::array outputs{
    PassOutput{L"Shadow depth > Shadow map", L"shadow-map", 1},
    PassOutput{L"Light visibility (Shadow map) > Visibility mask", L"visibility", 1},
    PassOutput{L"Final lighting (Visibility mask) > Color", L"lighting", 0}
};

class Renderer {
public:
    Renderer(graphics::Device &graphics, const std::filesystem::path &assets);

    void set_scene(const Scene &scene);
    void resize(unsigned width, unsigned height);
    void draw(const Camera &camera, Technique technique, Output output);
    std::vector<std::uint8_t> capture();

private:
    void make_pipelines(const std::filesystem::path &assets);
    void make_shadow_map();
    void draw_shadow_map(ID3D12GraphicsCommandList &list);
    void draw_visibility(ID3D12GraphicsCommandList &list, Technique technique);
    void draw_lighting(ID3D12GraphicsCommandList &list);
    void draw_preview(ID3D12GraphicsCommandList &list, Output output);

    D3D12_CPU_DESCRIPTOR_HANDLE rtv(unsigned slot) const;
    D3D12_CPU_DESCRIPTOR_HANDLE dsv(unsigned slot) const;
    D3D12_GPU_DESCRIPTOR_HANDLE srv(unsigned slot) const;

    graphics::Device &graphics_;
    Microsoft::WRL::ComPtr<ID3D12DescriptorHeap> rtvs_, dsvs_, srvs_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> shadow_pipeline_, lighting_pipeline_, preview_pipeline_;
    std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, techniques.size()> visibility_pipelines_;
    Microsoft::WRL::ComPtr<ID3D12Resource> vertices_, shadow_, view_depth_, visibility_, lighting_, preview_;
    DirectX::XMFLOAT4X4 light_view_projection_{};
    DirectX::XMFLOAT4 direction_to_light_{};
    unsigned vertex_count_ = 0;
    unsigned width_ = 0;
    unsigned height_ = 0;
};

} // namespace tajs::renderer
