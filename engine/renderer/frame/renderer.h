#pragma once

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/diagnostics/gpu_timestamps.h"
#include "engine/graphics/memory/hdr_texture.h"
#include "engine/renderer/geometry/scene.h"
#include "engine/renderer/emitters/lights.h"
#include "engine/renderer/materials/material_textures.h"
#include "engine/renderer/visibility/frustum_culling.h"
#include "engine/renderer/transport/ray_acceleration.h"
#include "engine/renderer/shadows/local_shadow_maps.h"

#include <array>
#include <unordered_map>

namespace tajs::renderer {

enum class FrameDestination { Offscreen, Window };
enum class Technique { Hard, Filtered, Soft, RayTraced };
enum class Output { ShadowMap, Visibility, Lighting, Occlusion, Depth, Normals, Reflections, BaseColor, Roughness, Metallic, Emission, ProbeDiffuse, PathReference };
enum class Stage : unsigned { Culling, Shadow, Surface, Visibility, Occlusion, Probes, Lighting, Reflections, Materials, Reference, Reconstruction, Preview, Count };

struct FrameOptions {
    Technique technique = Technique::Hard;
    Output output = Output::Lighting;
    bool ambient_occlusion = true;
    bool ray_ambient_occlusion = false;
    bool screen_reflections = false;
    bool hybrid_reflections = false;
    bool temporal_antialiasing = false;
    float exposure_ev = 0;
    float ao_radius = 1.15f;
    float ao_intensity = 2.4f;
    float reflection_range = 28;
    float reflection_strength = 0.35f;
    float shadow_filter_scale = 1;
    bool gpu_frustum_culling = true;
    unsigned reference_samples = 32;
    unsigned reference_bounces = 3;
    bool diffuse_probes = false;
    float probe_spacing = 1.25f;
    float probe_radius = 12.0f;
    float probe_strength = 1.0f;
};

FrameOptions frame_options(const scene::RenderSettings &settings);

struct SceneUploadStats {
    unsigned meshes_in_use = 0;
    unsigned mesh_uploads = 0;
    unsigned texture_uploads = 0;
    std::size_t instance_bytes = 0;
    bool ray_tlas_rebuilt = false;
    bool ray_blas_uploaded = false;
    bool ray_tlas_refitted = false;
};

struct PassTimings {
    std::array<double, static_cast<unsigned>(Stage::Count)> milliseconds{};
    double stage(Stage stage) const { return milliseconds[static_cast<unsigned>(stage)]; }
};

struct ShadowTechnique {
    const wchar_t *label;
    const wchar_t *file_stem;
    const char *shader_file;
};

inline constexpr std::array techniques{
    ShadowTechnique{L"Hard shadows", L"hard", "HardVisibility.dxil"},
    ShadowTechnique{L"Filtered shadows", L"filtered", "FilteredVisibility.dxil"},
    ShadowTechnique{L"Contact-hardening shadows", L"soft", "SoftVisibility.dxil"},
    ShadowTechnique{L"Software ray-traced shadows", L"ray", "RayVisibility.dxil"}
};

struct PassOutput {
    const wchar_t *label;
    const wchar_t *file_stem;
    const wchar_t *name;
    unsigned preview_mode;
    Stage stage;
};

inline constexpr std::array outputs{
    PassOutput{L"Light depth", L"shadow-map", L"Shadow map", 1, Stage::Shadow},
    PassOutput{L"Direct-light visibility", L"visibility", L"Visibility mask", 1, Stage::Visibility},
    PassOutput{L"Composited scene", L"lighting", L"Final lighting", 0, Stage::Lighting},
    PassOutput{L"Ambient visibility", L"occlusion", L"Ambient occlusion", 1, Stage::Occlusion},
    PassOutput{L"Logarithmic camera depth", L"depth", L"Camera depth", 2, Stage::Surface},
    PassOutput{L"World-space surface normals", L"normals", L"Surface normals", 3, Stage::Surface},
    PassOutput{L"Reflected radiance and hit confidence", L"reflections", L"Screen reflections", 4, Stage::Reflections},
    PassOutput{L"Material base color", L"base-color", L"Base color", 5, Stage::Materials},
    PassOutput{L"Material roughness", L"roughness", L"Roughness", 1, Stage::Materials},
    PassOutput{L"Material metallic", L"metallic", L"Metallic", 1, Stage::Materials},
    PassOutput{L"Material emission", L"emission", L"Emission", 0, Stage::Materials},
    PassOutput{L"Diffuse lighting from world-space probes", L"probe-diffuse", L"Probe diffuse", 0, Stage::Probes},
    PassOutput{L"Progressive scene-linear software reference", L"path-reference", L"Path reference", 0, Stage::Reference}
};

inline constexpr std::array viewport_outputs{
    Output::Lighting, Output::Depth, Output::Normals, Output::ShadowMap,
    Output::Visibility, Output::Occlusion, Output::Reflections,
    Output::BaseColor, Output::Roughness, Output::Metallic, Output::Emission, Output::ProbeDiffuse, Output::PathReference
};

class Renderer {
public:
    Renderer(graphics::Device &graphics, const std::filesystem::path &assets);

    SceneUploadStats set_scene(const scene::SceneDocument &document, bool ray_queries);
    void resize(unsigned width, unsigned height);
    void draw(const scene::Camera &camera, FrameOptions options, FrameDestination destination = FrameDestination::Offscreen,
              const scene::Bounds *selection = nullptr);
    std::vector<std::uint8_t> capture();
    platform::LinearImage capture_linear(Output output = Output::Lighting);
    unsigned path_samples() const { return path_samples_; }
    bool temporal_pending() const { return temporal_settle_ != 0; }
    const PassTimings &timings() const { return timings_; }

private:
    void make_pipelines(const std::filesystem::path &assets);
    void make_shadow_map();
    void make_primitive_meshes();
    void draw_geometry(ID3D12GraphicsCommandList &list, bool camera_pass = true) const;
    void draw_shadow_map(ID3D12GraphicsCommandList &list);
    void draw_local_shadow_maps(ID3D12GraphicsCommandList &list);
    void draw_surfaces(ID3D12GraphicsCommandList &list);
    void draw_visibility(ID3D12GraphicsCommandList &list, FrameOptions options, const DirectX::XMMATRIX &view_projection);
    void draw_occlusion(ID3D12GraphicsCommandList &list, const DirectX::XMMATRIX &projection,
                        const DirectX::XMMATRIX &inverse_view, FrameOptions options);
    void draw_lighting(ID3D12GraphicsCommandList &list, FrameOptions options, const DirectX::XMMATRIX &inverse_view);
    void prepare_probes(FrameOptions options);
    void draw_probes(ID3D12GraphicsCommandList &list);
    void draw_sky(ID3D12GraphicsCommandList &list, const DirectX::XMMATRIX &inverse_view);
    void ensure_path_history();
    void draw_reference(ID3D12GraphicsCommandList &list, const DirectX::XMMATRIX &inverse_view);
    void draw_reflections(ID3D12GraphicsCommandList &list, const DirectX::XMMATRIX &view_projection, bool hybrid);
    void ensure_temporal_history();
    void draw_temporal(ID3D12GraphicsCommandList &list, const DirectX::XMMATRIX &inverse_view);
    void draw_material_preview(ID3D12GraphicsCommandList &list, Output output);
    void draw_preview(ID3D12GraphicsCommandList &list, FrameOptions options, const scene::Bounds *selection, bool temporal,
                      const scene::Camera &camera);

    graphics::Device &graphics_;
    PassTimings timings_;
    graphics::GpuTimestamps timestamps_;
    graphics::DescriptorHeap rtvs_, dsvs_, srvs_, material_samplers_;
    MaterialTextures material_textures_;
    FrustumCulling culling_;
    LocalShadowMaps local_shadows_;
    Microsoft::WRL::ComPtr<ID3D12RootSignature> root_;
    Microsoft::WRL::ComPtr<ID3D12PipelineState> shadow_pipeline_, local_shadow_pipeline_, lighting_pipeline_, preview_pipeline_,
                                                outline_pipeline_, occlusion_pipeline_, ray_ao_pipeline_, surface_pipeline_,
                                                reflections_pipeline_, material_pipeline_, sky_pipeline_,
                                                path_pipeline_, hybrid_reflections_pipeline_, temporal_pipeline_, probe_pipeline_;
    std::array<Microsoft::WRL::ComPtr<ID3D12PipelineState>, techniques.size()> visibility_pipelines_;
    Microsoft::WRL::ComPtr<ID3D12Resource> shadow_, view_depth_, visibility_, lighting_,
                                          occlusion_, preview_, normals_, geometric_normals_, reflections_, material_preview_, ray_nodes_, ray_triangles_,
                                          ray_blas_nodes_, ray_instances_, ray_materials_, light_buffer_, local_shadow_matrices_,
                                          probe_atlas_;
    std::array<Microsoft::WRL::ComPtr<ID3D12Resource>, 2> path_history_;

    struct TemporalHistory {
        Microsoft::WRL::ComPtr<ID3D12Resource> color, depth;
    };
    std::array<TemporalHistory, 2> temporal_history_;
    DirectX::XMFLOAT4X4 temporal_previous_view_{};
    DirectX::XMFLOAT4X4 temporal_camera_{};
    FrameOptions temporal_inputs_{};
    unsigned temporal_frames_ = 0;
    unsigned temporal_settle_ = 0;
    bool temporal_resolved_ = false;
    Microsoft::WRL::ComPtr<ID3D12Resource> frame_buffer_;
    graphics::SampledTexture environment_texture_;
    scene::Environment environment_;
    DirectX::XMFLOAT4X4 path_view_{};
    unsigned path_samples_ = 0;
    unsigned path_bounces_ = 0;
    DirectX::XMFLOAT4X4 light_view_projection_{};
    DirectX::XMFLOAT4 direction_to_light_{};
    struct ResidentMesh {
        std::shared_ptr<const RayBlas> blas;
        std::vector<Vertex> corners;
        Microsoft::WRL::ComPtr<ID3D12Resource> vertices, indices;
        D3D12_VERTEX_BUFFER_VIEW vertex_view{};
        D3D12_INDEX_BUFFER_VIEW index_view{};
    };

    ResidentMesh upload_mesh(std::span<const Vertex> vertices, std::span<const std::uint32_t> indices);
    std::array<ResidentMesh, 2> meshes_;
    std::unordered_map<const assets::MeshAsset *, ResidentMesh> imported_meshes_;
    Microsoft::WRL::ComPtr<ID3D12Resource> instance_buffer_;
    std::vector<SceneInstance> instances_;
    std::vector<InstanceData> instance_data_;
    std::vector<CullingBatch> batches_;
    bool camera_culling_ = false;
    scene::Bounds world_bounds_{};
    DirectX::XMFLOAT4 probe_origin_spacing_{};
    std::array<std::uint32_t, 3> probe_dimensions_{};
    float probe_radius_ = 0;
    bool probes_valid_ = false;
    std::vector<AnalyticLight> lights_;
    RayAcceleration acceleration_;
    std::vector<std::byte> ray_material_bytes_;
    bool ray_gpu_current_ = false;
    bool directional_shadow_ready_ = false;
    bool local_shadows_ready_ = false;
    unsigned width_ = 0;
    unsigned height_ = 0;
};

} // namespace tajs::renderer
