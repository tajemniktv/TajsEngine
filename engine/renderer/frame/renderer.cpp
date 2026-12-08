#include "engine/renderer/frame/renderer.h"
#include "engine/renderer/frame/frame_layout.h"

#include "engine/graphics/memory/hdr_texture.h"
#include "engine/graphics/resources/resource.h"
#include "engine/scene/render_settings.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::renderer {
namespace {
using namespace DirectX;
using namespace frame_layout;
using graphics::check;
using graphics::Device;
using scene::Bounds;
using scene::Camera;

struct FrameConstants {
    XMFLOAT4X4                    view_projection;
    XMFLOAT4X4                    light_view_projection;
    XMFLOAT4                      direction_to_light;
    XMFLOAT4                      camera_position;
    float                         reflection_distance;
    std::uint32_t                 material_descriptor_base = 0;
    std::uint32_t                 material_sampler_base = 0;
    std::uint32_t                 frame_padding = 0;
    XMFLOAT4                      environment_controls;
    std::array<std::uint32_t, 4U> path_options{};
    XMFLOAT4                      ambient_controls;
    XMFLOAT4X4                    previous_view_projection;
    XMFLOAT4                      temporal_controls;
    XMFLOAT4                      probe_origin_spacing;
    std::array<std::uint32_t, 4U> probe_dimensions{};
    XMFLOAT4                      probe_controls;
    XMFLOAT4                      camera_clip_distances;
    XMFLOAT4X4                    previous_surface_view_projection;
    XMFLOAT4                      surface_controls;
    XMFLOAT4X4                    surface_inverse_view_projection;
    XMFLOAT4                      environment_rotation;
    std::array<XMFLOAT4, 9U>      environment_irradiance{};
    XMFLOAT4                      camera_medium_absorption;
    XMFLOAT4                      camera_medium_scattering;
};

static_assert(offsetof(FrameConstants, environment_controls) == 176U);
static_assert(offsetof(FrameConstants, path_options) == 192U);
static_assert(offsetof(FrameConstants, ambient_controls) == 208U);
static_assert(offsetof(FrameConstants, previous_view_projection) == 224U);
static_assert(offsetof(FrameConstants, temporal_controls) == 288U);
static_assert(offsetof(FrameConstants, probe_origin_spacing) == 304U);
static_assert(offsetof(FrameConstants, probe_dimensions) == 320U);
static_assert(offsetof(FrameConstants, probe_controls) == 336U);
static_assert(offsetof(FrameConstants, camera_clip_distances) == 352U);
static_assert(offsetof(FrameConstants, previous_surface_view_projection) == 368U);
static_assert(offsetof(FrameConstants, surface_controls) == 432U);
static_assert(offsetof(FrameConstants, surface_inverse_view_projection) == 448U);
static_assert(offsetof(FrameConstants, environment_rotation) == 512U);
static_assert(offsetof(FrameConstants, environment_irradiance) == 528U);
static_assert(offsetof(FrameConstants, camera_medium_absorption) == 672U);
static_assert(offsetof(FrameConstants, camera_medium_scattering) == 688U);
static_assert(sizeof(FrameConstants) == 704U);
constexpr std::size_t frame_alignment{D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT};
static_assert(std::has_single_bit(frame_alignment));
constexpr auto frame_alignment_mask = frame_alignment - 1U;
constexpr auto frame_buffer_bytes = (sizeof(FrameConstants) + frame_alignment_mask) & ~frame_alignment_mask;

struct PreviewConstants {
    std::uint32_t                  mode = 0U;
    float                          exposure_ev = 0.0F;
    std::uint32_t                  reflections = 0U;
    float                          camera_near = 0.0F;
    float                          camera_far = 0.0F;
    float                          reflection_strength = 0.0F;
    std::array<std::uint32_t, 10U> padding{};
};

static_assert(sizeof(PreviewConstants) == pass_constant_count * sizeof(std::uint32_t));

void write_constants(ID3D12Resource& buffer, std::span<std::byte const> bytes) {
    constexpr D3D12_RANGE no_read{.Begin = 0U, .End = 0U};
    void*                 mapped{};
    check(buffer.Map(0U, &no_read, &mapped), "Map frame constants");
    static_cast<void>(std::ranges::copy(bytes, static_cast<std::byte*>(mapped)));
    D3D12_RANGE const written{.Begin = 0U, .End = bytes.size()};
    buffer.Unmap(0U, &written);
}

void draw_viewport_overlay(ID3D12GraphicsCommandList& list, ID3D12PipelineState* pipeline, std::span<OverlayTriangle const> const overlay) {
    if (overlay.empty()) {
        return;
    }
    constexpr unsigned constant_count = sizeof(OverlayTriangle) / sizeof(std::uint32_t);
    static_assert(constant_count == 7U && constant_count <= pass_constant_count);
    list.SetPipelineState(pipeline);
    list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    for (auto const& triangle : overlay) {
        list.SetGraphicsRoot32BitConstants(2U, constant_count, &triangle, 0U);
        list.DrawInstanced(3U, 1U, 0U, 0U);
    }
}

std::shared_ptr<RenderResources> resources_for(Device& device, std::shared_ptr<RenderResources> resources) {
    if (resources && &resources->device() != &device) {
        throw std::invalid_argument("Render resources belong to another graphics device.");
    }
    return resources ? resources : std::make_shared<RenderResources>(device);
}
} // namespace

Renderer::Renderer(Device& graphics, std::filesystem::path const& assets, std::shared_ptr<RenderResources> resources,
                   scene::DescriptorBinding const descriptor_binding)
    : graphics_(graphics), resources_(resources_for(graphics, std::move(resources))), descriptor_binding_(descriptor_binding),
      material_capacity_(MaterialTextures::capacity_for(graphics, descriptor_binding)),
      rtvs_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, frame_rtv_count),
      dsvs_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, frame_dsv_count),
      srvs_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, material_texture_srv + material_capacity_,
            D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, nullptr, graphics::CommandQueue::slot_count,
            graphics.capabilities().gpu_descriptor_copy),
      material_samplers_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, material_sampler_count,
                         D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE),
      scene_(*resources_, assets, srvs_, material_capacity_), shadows_(graphics, dsvs_, srvs_),
      pipelines_(graphics, assets, material_capacity_, material_samplers_), targets_{graphics, rtvs_, dsvs_, srvs_},
      depth_pyramid_(graphics, assets), probes_{graphics, rtvs_, srvs_}, history_(graphics, rtvs_, srvs_),
      fsr_(graphics, assets, srvs_, fsr_output_srv) {
    auto& device = graphics.native();
    frame_slots_.reserve(graphics::CommandQueue::slot_count);
    for (unsigned index = 0U; index < graphics::CommandQueue::slot_count; ++index) {
        static_cast<void>(frame_slots_.emplace_back(graphics));
    }
    constexpr D3D12_SHADER_RESOURCE_VIEW_DESC unused{
        .Format = scene_color_format,
        .ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Texture2D = {.MostDetailedMip = 0U, .MipLevels = 1U, .PlaneSlice = 0U, .ResourceMinLODClamp = 0.0F}};
    device.CreateShaderResourceView(nullptr, &unused, srvs_.cpu(probe_atlas_srv));
    // Light tree, cascaded shadows and probe metadata own t128..132 from their constructors.
    for (unsigned descriptor = visibility_buffer_srv; descriptor < material_bindings_srv; ++descriptor) {
        device.CreateShaderResourceView(nullptr, &unused, srvs_.cpu(descriptor));
    }
    device.CreateShaderResourceView(nullptr, &unused, srvs_.cpu(primary_vertex_modulation_srv));
    device.CreateShaderResourceView(nullptr, &unused, srvs_.cpu(fsr_output_srv));
    D3D12_SHADER_RESOURCE_VIEW_DESC const null_geometry{
        .Format = DXGI_FORMAT_R32_TYPELESS,
        .ViewDimension = D3D12_SRV_DIMENSION_BUFFER,
        .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
        .Buffer = {.FirstElement = 0U, .NumElements = 1U, .StructureByteStride = 0U, .Flags = D3D12_BUFFER_SRV_FLAG_RAW}};
    device.CreateShaderResourceView(nullptr, &null_geometry, srvs_.cpu(visibility_geometry_srv));
    structured_view(device, nullptr, 1U, graphics::d3d_uint<sizeof(InstanceData)>(), srvs_.cpu(visibility_instances_srv));
    auto null_primary = unused;
    null_primary.Format = DXGI_FORMAT_R32G32_UINT;
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(primary_material_srv));
    device.CreateShaderResourceView(nullptr, &null_primary, srvs_.cpu(visibility_buffer_srv));
    structured_view(device, nullptr, 1U, 80U, srvs_.cpu(primary_instances_srv));
}

Renderer::~Renderer() {
    try {
        graphics_.wait_idle();
    } catch (...) {
        // Explicit shutdown reports validation errors. Destruction cannot throw.
    }
}

Renderer::FrameSlot::FrameSlot(Device& device)
    : timestamps(device, static_cast<unsigned>(Stage::Count)),
      constants(graphics::create_buffer(device.native(), frame_buffer_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                        L"Frame constants")),
      preview_constants(graphics::create_buffer(device.native(), frame_buffer_bytes, D3D12_HEAP_TYPE_UPLOAD,
                                                D3D12_RESOURCE_STATE_GENERIC_READ, L"Display and overlay constants")) {}

void Renderer::FrameSlot::read_timings(PassTimings& timings) const {
    timestamps.read(timings.milliseconds, timings.available);
    for (unsigned index = 0U; index < stages.size(); ++index) {
        if (!stages[index]) {
            timings.milliseconds[index] = 0.0;
            timings.available[index] = false;
        }
    }
}

FrameOptions frame_options(scene::RenderSettings const& settings) {
    return {.technique = static_cast<Technique>(settings.shadow_method),
            .ambient_occlusion = settings.ao_enabled,
            .ray_ambient_occlusion = settings.ao_method == scene::AmbientOcclusionMethod::RayTraced,
            .screen_reflections = settings.reflections_enabled,
            .hybrid_reflections = settings.reflection_method == scene::ReflectionMethod::ScreenSpaceWithRayFallback,
            .temporal_antialiasing = settings.reconstruction_method == scene::ReconstructionMethod::TemporalAA ||
                                     (settings.reconstruction_method == scene::ReconstructionMethod::Fsr &&
                                      settings.fsr_fallback == scene::FsrFallback::TemporalAA),
            .exposure_ev = settings.exposure_ev,
            .ao_radius = settings.ao_radius,
            .ao_intensity = settings.ao_intensity,
            .reflection_range = settings.reflection_range,
            .reflection_strength = settings.reflection_strength,
            .shadow_filter_scale = settings.shadow_filter_scale,
            .gpu_frustum_culling = settings.gpu_frustum_culling,
            .gpu_occlusion_culling = settings.gpu_occlusion_culling,
            .visibility_buffer = settings.primary_visibility == scene::PrimaryVisibility::VisibilityBuffer,
            .reference_samples = settings.path_sample_limit,
            .continuous_reference = settings.path_continuous,
            .reference_bounces = settings.path_max_bounces,
            .reference_samples_per_frame = settings.path_samples_per_frame,
            .reference_denoise = settings.path_denoise,
            .diffuse_probes = settings.diffuse_indirect == scene::DiffuseIndirect::Probes,
            .probe_spacing = settings.probe_spacing,
            .probe_radius = settings.probe_radius,
            .probe_strength = settings.probe_strength,
            .software_primary = settings.primary_visibility == scene::PrimaryVisibility::SoftwareRay,
            .path_transport = settings.lighting_transport == scene::LightingTransport::Path,
            .probe_updates_per_frame = settings.probe_updates_per_frame,
            .fsr_quality =
                settings.reconstruction_method == scene::ReconstructionMethod::Fsr ? static_cast<unsigned>(settings.fsr_quality) : 0U,
            .fsr_sharpness = settings.fsr_sharpness,
            .frame_generation = settings.frame_generation,
            .descriptor_binding = settings.descriptor_binding};
}

SceneUploadStats Renderer::set_world(scene::RenderWorldSnapshot world, bool const ray_queries) {
    std::optional<scene::RenderWorldSnapshot> source;
    TerrainLodSelection                       selection;
    if (std::ranges::any_of(world.sections, [](auto const& section) { return section.terrain_lods != nullptr; })) {
        source = world;
        selection = select_terrain_lods(world, world.camera, targets_.display_width_, targets_.display_height_,
                                        last_plan_.requested.output == Output::PathReference);
        apply_terrain_lods(world, selection.levels);
    }
    auto const stats = publish_world(std::move(world), ray_queries);
    terrain_source_ = std::move(source);
    terrain_levels_ = std::move(selection.levels);
    terrain_lod_status_ = selection.status;
    terrain_ray_queries_ = ray_queries;
    return stats;
}

SceneUploadStats Renderer::publish_world(scene::RenderWorldSnapshot world, bool const ray_queries) {
    auto const publication = scene_.publish(std::move(world), ray_queries, shadows_);
    if (publication.radiance_changed || publication.temporal_changed) {
        history_.scene_changed(publication.temporal_changed);
        fsr_.invalidate(publication.temporal_changed);
    }
    if (publication.probes_full_invalidation) {
        probes_.invalidate();
    } else if (!publication.probe_dirty_bounds.empty()) {
        probes_.invalidate(publication.probe_dirty_bounds, publication.probe_shadow_range);
    }
    return publication.stats;
}

void Renderer::resize(unsigned const width, unsigned const height) {
    if (width == targets_.display_width_ && height == targets_.display_height_)
        return;
    if (targets_.resize(width, height)) {
        history_.resize(width, height);
        reset_surface_history();
        last_plan_ = {};
    }
}

void Renderer::prepare(Camera const& camera, FrameOptions const& requested) {
    if (requested.descriptor_binding != descriptor_binding_) {
        throw std::invalid_argument("Descriptor binding changes require recreating the renderer before scene publication.");
    }
    if (targets_.display_width_ == 0U || targets_.display_height_ == 0U)
        return;
    if (terrain_source_) {
        // Independent reference renders retain the authored geometry. Other
        // providers share one selected publication, including rays and shadows.
        auto selection = select_terrain_lods(*terrain_source_, camera, targets_.display_width_, targets_.display_height_,
                                             requested.output == Output::PathReference);
        if (selection.levels != terrain_levels_) {
            auto world = *terrain_source_;
            world.camera = camera;
            apply_terrain_lods(world, selection.levels);
            static_cast<void>(publish_world(std::move(world), terrain_ray_queries_));
            terrain_levels_ = std::move(selection.levels);
        }
        terrain_lod_status_ = selection.status;
    }
    static_cast<void>(fsr_.prepare(targets_.display_width_, targets_.display_height_, camera, requested));
    auto const& status = fsr_.status();
    if (targets_.resize(status.render_width, status.render_height, status.display_width, status.display_height)) {
        history_.resize(status.render_width, status.render_height);
        reset_surface_history();
        last_plan_ = {};
    }
    if (requested.frame_generation && fsr_.inputs_ready())
        targets_.prepare_presentation();
}

void Renderer::draw(Camera const& camera, FrameOptions requested, FrameExecution const execution, Bounds const* selection,
                    std::span<OverlayTriangle const> const overlay) {
    if (targets_.preview_ == nullptr) {
        throw std::logic_error("Resize the renderer to a nonempty resolution before rendering.");
    }
    prepare(camera, requested);
    auto const slot = graphics_.command_slot();
    static_cast<void>(graphics_.begin());
    record(camera, requested, selection, overlay);
    bool const wait = execution == FrameExecution::Wait;
    graphics_.submit(wait);
    if (wait) {
        frame_slots_[slot].read_timings(timings_);
    }
}

void Renderer::record(Camera const& camera, FrameOptions requested, Bounds const* selection, std::span<OverlayTriangle const> overlay) {
    if (requested.descriptor_binding != descriptor_binding_) {
        throw std::invalid_argument("Descriptor binding changes require recreating the renderer before scene publication.");
    }
    auto& list = graphics_.recording_list();
    if (targets_.preview_ == nullptr) {
        throw std::logic_error("Resize the renderer to a nonempty resolution before recording.");
    }
    lighting_draws_ = {};
    auto const        ray_scene = !scene_.ray_ready()         ? RaySceneStatus::Unavailable
                                  : scene_.has_ray_geometry() ? RaySceneStatus::Populated
                                                              : RaySceneStatus::Empty;
    FrameAvailability availability{.ray_scene = ray_scene,
                                   .has_instances = scene_.has_instances(),
                                   .has_local_shadow_views = shadows_.has_local_views(),
                                   .directional_shadow_cached = shadows_.directional_ready(),
                                   .local_shadows_cached = shadows_.local_ready(),
                                   .has_view_layers = scene_.has_view_layers(),
                                   .fsr_available = fsr_.active(),
                                   .perspective_camera = camera.projection_kind == scene::CameraProjection::Perspective,
                                   .presentation_inputs = fsr_.inputs_ready(),
                                   .has_nontriangles = scene_.has_nontriangles(),
                                   .has_medium_interfaces = scene_.has_medium_interfaces() || camera.medium_absorption.x > 0.F ||
                                                            camera.medium_absorption.y > 0.F || camera.medium_absorption.z > 0.F ||
                                                            camera.medium_scattering.x > 0.F || camera.medium_scattering.y > 0.F ||
                                                            camera.medium_scattering.z > 0.F,
                                   .has_complex_path_transport = scene_.has_complex_path_transport()};
    auto              plan = make_frame_plan(requested, availability);
    if (plan.pass(Stage::Shadow).required) {
        shadows_.prepare_view(camera, static_cast<float>(targets_.width_) / static_cast<float>(targets_.height_));
        availability.directional_shadow_cached = shadows_.directional_ready();
        plan = make_frame_plan(requested, availability);
    }
    if (plan.uses_probes &&
        (!std::isfinite(requested.probe_strength) || requested.probe_strength < 0.0F ||
         !probes_.prepare(camera.position, requested.probe_spacing, requested.probe_radius, requested.probe_updates_per_frame))) {
        availability.probe_grid_valid = false;
        plan = make_frame_plan(requested, availability);
    }
    if (plan.uses_probes && probes_.needs_update()) {
        history_.lighting_changed();
    }
    auto const& options = plan.effective;
    auto const  width = static_cast<float>(targets_.width_);
    auto const  height = static_cast<float>(targets_.height_);
    auto        projection = camera.projection(static_cast<float>(targets_.display_width_) / static_cast<float>(targets_.display_height_));
    auto const  camera_view = camera.view();
    unsigned    samples_this_frame = 0U;
    if (plan.pass(Stage::Reference).required) {
        XMFLOAT4X4 stable_view_projection{};
        XMStoreFloat4x4(&stable_view_projection, camera_view * projection);
        history_.begin_path(stable_view_projection, camera, options.reference_bounces, plan.raster_path_primary);
        auto const limit = options.continuous_reference ? std::numeric_limits<unsigned>::max() : std::max(1U, options.reference_samples);
        plan.set_reference_saturated(history_.path_samples() >= limit);
        if (history_.path_samples() < limit) {
            samples_this_frame =
                std::min(std::clamp(options.reference_samples_per_frame, 1U, scene::RenderSettings::max_reference_samples_per_frame),
                         limit - history_.path_samples());
        }
    }
    bool const temporal = plan.executes(Stage::Reconstruction);
    if (plan.executes(Stage::Upscaling)) {
        projection = fsr_.begin(projection, camera, options);
    } else if (temporal) {
        projection = history_.begin_temporal(camera_view, projection, camera, options);
    } else if (plan.raster_path_primary) {
        projection = history_.jitter_path_projection(projection, plan.executes(Stage::Reference));
    }
    if (plan.effective.frame_generation && !plan.executes(Stage::Upscaling)) {
        projection = fsr_.begin(projection, camera, options);
    }
    auto const     view_projection = camera_view * projection;
    auto const     inverse_view = XMMatrixInverse(nullptr, view_projection);
    FrameConstants frame{};
    XMStoreFloat4x4(&frame.view_projection, view_projection);
    XMStoreFloat4x4(&frame.surface_inverse_view_projection, inverse_view);
    auto centered_view = camera_view;
    centered_view.r[3] = XMVectorSet(0.0F, 0.0F, 0.0F, 1.0F);
    auto const centered_inverse_projection = XMMatrixInverse(nullptr, centered_view * projection);
    frame.light_view_projection = shadows_.light_view_projection();
    frame.direction_to_light = shadows_.direction_to_light();
    frame.camera_position = {camera.position.x, camera.position.y, camera.position.z, 1.0F};
    frame.camera_medium_absorption = {camera.medium_absorption.x, camera.medium_absorption.y, camera.medium_absorption.z,
                                      camera.medium_anisotropy};
    frame.camera_medium_scattering = {
        camera.medium_scattering.x, camera.medium_scattering.y, camera.medium_scattering.z,
        static_cast<float>((scene_.has_medium_interfaces() ? 1U : 0U) | (scene_.has_complex_path_transport() ? 2U : 0U))};
    frame.reflection_distance = options.reflection_range;
    frame.material_descriptor_base = material_texture_srv;
    frame.camera_clip_distances = {camera.near_distance_m, camera.far_distance_m,
                                   camera.projection_kind == scene::CameraProjection::Orthographic ? 1.0F : 0.0F,
                                   camera.reflected_y ? 1.0F : 0.0F};
    frame.previous_surface_view_projection = previous_surface_view_;
    frame.surface_controls = {1.0F / width, 1.0F / height, previous_surface_valid_ ? 1.0F : 0.0F, plan.path_transport ? 1.0F : 0.0F};
    float const yaw = XMConvertToRadians(scene_.environment().yaw_degrees);
    frame.environment_controls = {std::cos(yaw), std::sin(yaw), scene_.environment().strength, scene_.has_environment() ? 1.0F : 0.0F};
    auto const& orientation = scene_.environment().world_to_environment;
    frame.environment_rotation = {orientation[0], orientation[1], orientation[2], orientation[3]};
    if (auto const& image_based = scene_.environment().image_based; scene_.has_environment() && image_based) {
        frame.environment_controls.w = 2.F;
        for (std::size_t index = 0; index < image_based->irradiance.size(); ++index) {
            auto const coefficient = image_based->irradiance[index];
            frame.environment_irradiance[index] = {coefficient.x, coefficient.y, coefficient.z, 0};
        }
    }
    frame.path_options = {history_.path_samples(), options.reference_bounces, scene_.has_ray_geometry() ? 1U : 0U, samples_this_frame};
    frame.ambient_controls = {options.ao_radius, options.ao_intensity, 0.0F, 0.0F};
    bool const accumulate = plan.executes(Stage::Reference);
    frame.previous_view_projection = history_.previous_view();
    frame.temporal_controls.x = temporal && history_.temporal_valid() ? 1.0F : 0.0F;
    frame.temporal_controls.y = plan.raster_path_primary ? 1.0F : 0.0F;
    if (plan.uses_probes) {
        frame.probe_origin_spacing = probes_.origin_spacing();
        auto const& dimensions = probes_.dimensions();
        frame.probe_dimensions = {dimensions[0U], dimensions[1U], dimensions[2U], 1U};
        frame.probe_controls = {probes_.radius(), options.probe_strength, 0.0F, 0.0F};
    }
    plan.set_probes_cached(!probes_.needs_update());
    if (plan.executes(Stage::Denoise)) {
        history_.prepare_denoise();
    }

    if (plan.shared_surfaces) {
        targets_.prepare_primary();
    }
    if (plan.executes(Stage::Composition)) {
        bool const layers = plan.executes(Stage::ViewLayers);
        targets_.prepare_composition(layers, layers && scene_.has_refractive_layers(), layers && scene_.has_blended_refractive_layers());
    }
    if (plan.executes(Stage::DepthPrepass) && options.visibility_buffer) {
        targets_.prepare_visibility();
        scene_.prepare_visibility(list);
    }
    if (plan.executes(Stage::DepthPyramid)) {
        depth_pyramid_.prepare(*targets_.view_depth_.Get(), targets_.width_, targets_.height_);
    }
    surface_instances_address_ = plan.executes(Stage::Surface) ? scene_.surface_instances(graphics_.command_slot()) : 0;
    auto& slot = frame_slots_[graphics_.command_slot()];
    srvs_.begin_frame(graphics_.command_slot(), &list);
    if (slot.submitted) {
        slot.read_timings(timings_);
    }
    write_constants(*slot.constants.Get(), std::as_bytes(std::span(&frame, 1U)));
    camera_culling_ = plan.executes(Stage::Culling);
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Culling));
    if (camera_culling_) {
        scene_.cull(list, frame.view_projection);
    }

    bind_view(list, slot.constants->GetGPUVirtualAddress());
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Shadow));
    if (plan.update_directional_shadow) {
        shadows_.record_directional(list, scene_, *pipelines_.shadow_pipeline_.Get(), *pipelines_.local_shadow_pipeline_.Get());
    }
    if (plan.update_local_shadows) {
        shadows_.record_local(list, scene_, *pipelines_.local_shadow_pipeline_.Get());
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::DepthPrepass));
    if (plan.executes(Stage::DepthPrepass)) {
        draw_camera_depth(list, plan);
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::DepthPyramid));
    if (plan.executes(Stage::DepthPyramid)) {
        depth_pyramid_.record(list, *targets_.view_depth_.Get());
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::OcclusionCulling));
    if (plan.executes(Stage::OcclusionCulling)) {
        scene_.cull(list, frame.view_projection, &depth_pyramid_, options.gpu_frustum_culling);
        camera_culling_ = true;
        bind_view(list, slot.constants->GetGPUVirtualAddress());
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Surface));
    if (plan.executes(Stage::Surface)) {
        draw_surfaces(list, plan, centered_inverse_projection);
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Visibility));
    if (plan.executes(Stage::Visibility)) {
        draw_visibility(list, options, view_projection);
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Occlusion));
    if (plan.executes(Stage::Occlusion)) {
        draw_occlusion(list, projection, inverse_view, options);
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Probes));
    if (plan.executes(Stage::Probes)) {
        probes_.record(list, *pipelines_.probe_pipeline_.Get());
        viewport(list, targets_.width_, targets_.height_);
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Lighting));
    if (plan.executes(Stage::Lighting)) {
        draw_lighting(list, options, centered_inverse_projection);
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Reflections));
    if (plan.executes(Stage::Reflections)) {
        draw_reflections(list, view_projection, options.hybrid_reflections);
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Materials));
    if (plan.executes(Stage::Materials)) {
        draw_material_preview(list, options);
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Reference));
    if (accumulate) {
        auto* pipeline = plan.complex_path_transport ? pipelines_.path_pipeline_.Get() : pipelines_.path_opaque_pipeline_.Get();
        history_.record_path(list, centered_inverse_projection, *pipeline);
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Denoise));
    if (plan.executes(Stage::Denoise)) {
        history_.record_denoise(list, *pipelines_.path_denoise_pipeline_.Get(), accumulate);
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Composition));
    if (plan.executes(Stage::Composition)) {
        compose_radiance(list, plan);
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::ViewLayers));
    if (plan.executes(Stage::ViewLayers)) {
        draw_view_layers(list, options, camera_view);
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Reconstruction));
    if (temporal) {
        history_.record_temporal(list, *pipelines_.temporal_pipeline_.Get());
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Upscaling));
    if (plan.executes(Stage::Upscaling)) {
        fsr_.record(list, slot.constants->GetGPUVirtualAddress(), *targets_.composited_radiance_.Get(), *targets_.view_depth_.Get(),
                    *targets_.motion_.Get(), camera, options);
        bind_view(list, slot.constants->GetGPUVirtualAddress());
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::PresentationInputs));
    if (plan.executes(Stage::PresentationInputs) && !plan.executes(Stage::Upscaling)) {
        fsr_.record(list, slot.constants->GetGPUVirtualAddress(), *targets_.composited_radiance_.Get(), *targets_.view_depth_.Get(),
                    *targets_.motion_.Get(), camera, options);
        bind_view(list, slot.constants->GetGPUVirtualAddress());
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Preview));
    viewport(list, targets_.display_width_, targets_.display_height_);
    auto const reference = plan.path_transport;
    auto const source = plan.executes(Stage::Upscaling)     ? fsr_output_srv
                        : plan.executes(Stage::Denoise)     ? history_.denoised_srv()
                        : temporal || reference             ? history_.preview_srv(reference, accumulate)
                        : plan.executes(Stage::Composition) ? composited_radiance_srv
                                                            : static_cast<unsigned>(options.output);
    XMFLOAT4X4 stable_view_projection{};
    XMStoreFloat4x4(&stable_view_projection, camera_view * camera.projection(static_cast<float>(targets_.display_width_) /
                                                                             static_cast<float>(targets_.display_height_)));
    PreviewInputs const preview{.view_projection = stable_view_projection,
                                .near_distance_m = camera.near_distance_m,
                                .far_distance_m = camera.far_distance_m,
                                .orthographic = frame.camera_clip_distances.z,
                                .source = source};
    FrameConstants      display{};
    display.view_projection = preview.view_projection;
    display.camera_clip_distances = frame.camera_clip_distances;
    write_constants(*slot.preview_constants.Get(), std::as_bytes(std::span(&display, 1U)));
    list.SetGraphicsRootConstantBufferView(0U, slot.preview_constants->GetGPUVirtualAddress());
    draw_preview(list, plan, preview, selection, overlay);
    if (plan.effective.frame_generation) {
        draw_preview(list, plan, preview, nullptr, {}, PreviewLayer::Scene);
        draw_preview(list, plan, preview, selection, overlay, PreviewLayer::Overlay);
    }
    slot.timestamps.stamp(list, static_cast<unsigned>(Stage::Count));
    if (plan.executes(Stage::Surface)) {
        Device::transition(list, *targets_.view_depth_.Get(), sampled_depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    }
    slot.timestamps.resolve(list);
    for (unsigned index = 0U; index < slot.stages.size(); ++index) {
        slot.stages[index] = plan.passes[index].execute;
    }
    slot.submitted = true;
    shadows_.finish_frame(plan.update_directional_shadow, plan.update_local_shadows);
    if (plan.executes(Stage::Surface)) {
        finish_surface_frame(frame.view_projection);
    }
    if (plan.executes(Stage::Probes)) {
        probes_.finish_update();
    }
    history_.finish_frame(frame.view_projection, options, samples_this_frame, temporal);
    last_camera_ = camera;
    last_preview_inputs_ = preview;
    last_plan_ = plan;
}

void Renderer::record_preview_overlay(Bounds const* selection, std::span<OverlayTriangle const> const overlay) {
    if (!last_plan_.executes(Stage::Preview)) {
        return;
    }
    auto&      list = graphics_.recording_list();
    auto const slot = graphics_.command_slot();
    srvs_.begin_frame(slot, &list);
    auto&          constants = *frame_slots_[slot].preview_constants.Get();
    FrameConstants display{};
    display.view_projection = last_preview_inputs_.view_projection;
    display.camera_clip_distances = {last_preview_inputs_.near_distance_m, last_preview_inputs_.far_distance_m,
                                     last_preview_inputs_.orthographic, 0.0F};
    write_constants(constants, std::as_bytes(std::span(&display, 1U)));

    bind_view(list, constants.GetGPUVirtualAddress());
    viewport(list, targets_.display_width_, targets_.display_height_);
    bool const depth = last_plan_.available() && last_plan_.effective.output == Output::Depth;
    if (depth) {
        Device::transition(list, *targets_.view_depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, sampled_depth);
    }
    draw_preview(list, last_plan_, last_preview_inputs_, selection, overlay);
    if (last_plan_.effective.frame_generation)
        draw_preview(list, last_plan_, last_preview_inputs_, selection, overlay, PreviewLayer::Overlay);
    if (depth) {
        Device::transition(list, *targets_.view_depth_.Get(), sampled_depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    }
}

void Renderer::bind_view(ID3D12GraphicsCommandList& list, D3D12_GPU_VIRTUAL_ADDRESS const constants) const {
    std::array const heaps{srvs_.native(), material_samplers_.native()};
    list.SetDescriptorHeaps(graphics::d3d_uint<heaps.size()>(), heaps.data());
    list.SetGraphicsRootSignature(pipelines_.root_.Get());
    list.SetGraphicsRootConstantBufferView(0U, constants);
    // A list can record multiple views that have identical root signatures but different heaps.
    for (auto const slot : {1U, 3U, 4U, 5U, 6U}) {
        list.SetGraphicsRootDescriptorTable(slot, srvs_.gpu(material_texture_srv));
    }
    list.SetGraphicsRootDescriptorTable(7U, material_samplers_.gpu(0U));
    list.SetGraphicsRootDescriptorTable(8U, srvs_.gpu(lights_srv));
    list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

PreviewTexture Renderer::preview_texture() const {
    if (!last_plan_.executes(Stage::Preview)) {
        return {};
    }
    return {.resource = targets_.preview_.Get(), .width = targets_.display_width_, .height = targets_.display_height_};
}

PreviewTexture Renderer::hudless_texture() const {
    if (!last_plan_.effective.frame_generation || !targets_.hudless_preview_)
        return {};
    return {.resource = targets_.hudless_preview_.Get(), .width = targets_.display_width_, .height = targets_.display_height_};
}

PreviewTexture Renderer::overlay_texture() const {
    if (!last_plan_.effective.frame_generation || !targets_.overlay_preview_)
        return {};
    return {.resource = targets_.overlay_preview_.Get(), .width = targets_.display_width_, .height = targets_.display_height_};
}

std::optional<graphics::FrameGenerationInput> Renderer::frame_generation_inputs() const {
    if (!last_plan_.effective.frame_generation || !fsr_.inputs_ready())
        return std::nullopt;
    auto const& camera = last_camera_;
    auto const& size = fsr_.status();
    auto const  jitter = fsr_.jitter();
    auto const  orientation = XMMatrixInverse(nullptr, camera.view());
    auto        vector = [](XMVECTOR value) {
        XMFLOAT3 result{};
        XMStoreFloat3(&result, XMVector3Normalize(value));
        return std::array{result.x, result.y, result.z};
    };
    graphics::FrameGenerationInput input{};
    input.depth = fsr_.depth();
    input.motion = fsr_.motion();
    input.render_width = size.render_width;
    input.render_height = size.render_height;
    input.display_width = size.display_width;
    input.display_height = size.display_height;
    input.jitter_x = jitter.x;
    input.jitter_y = jitter.y;
    input.frame_time_ms = fsr_.frame_time_ms();
    input.camera_near = camera.near_distance_m;
    input.camera_far = camera.far_distance_m == 0.0F ? std::numeric_limits<float>::max() : camera.far_distance_m;
    input.camera_fov_y = XMConvertToRadians(camera.vertical_fov_degrees);
    input.camera_position = {camera.position.x, camera.position.y, camera.position.z};
    input.camera_right = vector(orientation.r[0]);
    input.camera_up = vector(orientation.r[1] * (camera.reflected_y ? -1.F : 1.F));
    input.camera_forward = vector(orientation.r[2]);
    input.depth_inverted = false;
    input.depth_infinite = camera.far_distance_m == 0.0F;
    input.motion_vectors_jittered = true;
    input.reset = fsr_.frame_reset();
    return input;
}

void Renderer::reset_surface_history() {
    scene_.reset_surface_history();
    previous_surface_valid_ = false;
    history_.invalidate_scene();
    fsr_.invalidate();
}

void Renderer::camera_moved() {
    history_.scene_changed(false);
    fsr_.invalidate(false);
}

void Renderer::finish_surface_frame(XMFLOAT4X4 const& view_projection) {
    scene_.finish_surface_frame();
    previous_surface_view_ = view_projection;
    previous_surface_valid_ = true;
}

void Renderer::draw_camera_depth(ID3D12GraphicsCommandList& list, FramePlan const& plan) {
    viewport(list, targets_.width_, targets_.height_);
    auto const depth = dsvs_.cpu(1U);
    auto const visibility = rtvs_.cpu(visibility_buffer_rtv);
    bool const identity = plan.effective.visibility_buffer;
    if (identity) {
        Device::transition(list, *targets_.visibility_buffer_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                           D3D12_RESOURCE_STATE_RENDER_TARGET);
        list.ClearRenderTargetView(visibility, empty_background.data(), 0U, nullptr);
    }
    list.OMSetRenderTargets(identity ? 1U : 0U, identity ? &visibility : nullptr, FALSE, &depth);
    list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1.0F, 0U, 0U, nullptr);
    list.SetGraphicsRootShaderResourceView(surface_instances_root, surface_instances_address_);
    list.SetPipelineState(identity ? pipelines_.visibility_identity_pipeline_.Get() : pipelines_.visibility_depth_pipeline_.Get());
    if (identity) {
        // The visibility atlas encodes triangle identities only. Point and line
        // camera coverage is rasterized into the resolved products afterward.
        scene_.draw(list, camera_culling_, plan.path_transport);
    } else {
        scene_.draw(list, camera_culling_, pipelines_.geometry(pipelines_.visibility_depth_pipeline_.Get()), plan.path_transport);
    }
    if (identity) {
        Device::transition(list, *targets_.visibility_buffer_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    Device::transition(list, *targets_.view_depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, sampled_depth);
}

void Renderer::draw_surfaces(ID3D12GraphicsCommandList& list, FramePlan const& plan, XMMATRIX const& centered_inverse_projection) {
    constexpr auto                        sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto                        writable = D3D12_RESOURCE_STATE_RENDER_TARGET;
    std::array<ID3D12Resource*, 8U> const all_products{targets_.normals_.Get(),          targets_.geometric_normals_.Get(),
                                                       targets_.motion_.Get(),           targets_.surface_id_.Get(),
                                                       targets_.primary_material_.Get(), targets_.primary_uv_.Get(),
                                                       targets_.primary_coat_.Get(),     targets_.primary_vertex_modulation_.Get()};
    auto const                            product_count = plan.shared_surfaces ? 8U : 4U;
    bool const                            prepassed = plan.executes(Stage::DepthPrepass);
    auto const                            products = std::span(all_products).first(product_count);
    for (auto* product : products) {
        Device::transition(list, *product, sampled, writable);
    }
    viewport(list, targets_.width_, targets_.height_);
    std::array const all_targets{rtvs_.cpu(4U),
                                 rtvs_.cpu(7U),
                                 rtvs_.cpu(motion_rtv),
                                 rtvs_.cpu(surface_id_rtv),
                                 rtvs_.cpu(primary_material_rtv),
                                 rtvs_.cpu(primary_uv_rtv),
                                 rtvs_.cpu(primary_coat_rtv),
                                 rtvs_.cpu(primary_vertex_modulation_rtv)};
    auto const       targets = std::span(all_targets).first(product_count);
    auto const       depth = dsvs_.cpu(prepassed ? 2U : 1U);
    list.OMSetRenderTargets(product_count, targets.data(), FALSE, plan.effective.visibility_buffer ? nullptr : &depth);
    for (auto const target : targets) {
        list.ClearRenderTargetView(target, empty_background.data(), 0U, nullptr);
    }
    if (!prepassed) {
        list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1.0F, 0U, 0U, nullptr);
    }
    list.SetGraphicsRootShaderResourceView(surface_instances_root, surface_instances_address_);
    if (plan.effective.visibility_buffer) {
        list.SetPipelineState(plan.shared_surfaces ? pipelines_.visibility_resolve_shared_pipeline_.Get()
                                                   : pipelines_.visibility_resolve_pipeline_.Get());
        list.DrawInstanced(3U, 1U, 0U, 0U);
    } else if (plan.effective.software_primary) {
        XMFLOAT4X4 inverse{};
        XMStoreFloat4x4(&inverse, centered_inverse_projection);
        list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, &inverse, 0U);
        list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(ray_nodes_srv));
        list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
        list.SetPipelineState(pipelines_.software_primary_pipeline_.Get());
        list.DrawInstanced(3U, 1U, 0U, 0U);
    } else {
        auto* pipeline = prepassed
                             ? (plan.shared_surfaces ? pipelines_.shared_surface_prepassed_pipeline_.Get()
                                                     : pipelines_.surface_prepassed_pipeline_.Get())
                             : (plan.shared_surfaces ? pipelines_.shared_surface_pipeline_.Get() : pipelines_.surface_pipeline_.Get());
        list.SetPipelineState(pipeline);
        scene_.draw(list, camera_culling_, pipelines_.geometry(pipeline), plan.path_transport);
    }
    if (scene_.has_nontriangles() && (plan.effective.visibility_buffer || plan.effective.software_primary)) {
        // Exact D3D point/line raster coverage shares depth, material IDs, motion,
        // selection and normals with the triangle primary provider. It never
        // interprets a point/line primitive ID as a triangle atlas offset.
        bool const read_depth = plan.effective.visibility_buffer;
        if (read_depth)
            Device::transition(list, *targets_.view_depth_.Get(), sampled_depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        auto const writable_depth = dsvs_.cpu(1U);
        list.OMSetRenderTargets(product_count, targets.data(), FALSE, &writable_depth);
        auto* pipeline = plan.shared_surfaces ? pipelines_.shared_surface_pipeline_.Get() : pipelines_.surface_pipeline_.Get();
        scene_.draw(list, camera_culling_, pipelines_.geometry(pipeline), plan.path_transport, true);
        if (read_depth)
            Device::transition(list, *targets_.view_depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, sampled_depth);
    }
    for (auto* product : products) {
        Device::transition(list, *product, writable, sampled);
    }
    if (!prepassed) {
        Device::transition(list, *targets_.view_depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, sampled_depth);
    }
}

void Renderer::draw_visibility(ID3D12GraphicsCommandList& list, FrameOptions const& options, XMMATRIX const& view_projection) const {
    auto const technique = options.technique;
    Device::transition(list, *targets_.visibility_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    viewport(list, targets_.width_, targets_.height_);
    auto const target = rtvs_.cpu(0U);
    auto const depth = dsvs_.cpu(2U);
    bool const ray_traced = technique == Technique::RayTraced;
    list.OMSetRenderTargets(1U, &target, FALSE, ray_traced || options.software_primary ? nullptr : &depth);
    list.ClearRenderTargetView(target, visibility_background.data(), 0U, nullptr);
    list.SetPipelineState(pipelines_.visibility_pipelines_[static_cast<unsigned>(technique)].Get());
    if (options.software_primary) {
        std::array<std::uint32_t, pass_constant_count> const parameters{ray_traced ? 1U : 0U,
                                                                        technique == Technique::Soft       ? 2U
                                                                        : technique == Technique::Filtered ? 1U
                                                                                                           : 0U,
                                                                        std::bit_cast<std::uint32_t>(options.shadow_filter_scale)};
        list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, parameters.data(), 0U);
        list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(static_cast<unsigned>(Output::ShadowMap)));
        list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(ray_nodes_srv));
        list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
        list.SetPipelineState(pipelines_.primary_visibility_pipeline_.Get());
        list.DrawInstanced(3U, 1U, 0U, 0U);
    } else if (ray_traced) {
        XMFLOAT4X4 inverse{};
        XMStoreFloat4x4(&inverse, XMMatrixInverse(nullptr, view_projection));
        list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, &inverse, 0U);
        list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(static_cast<unsigned>(Output::Depth)));
        list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(ray_nodes_srv));
        list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
        list.DrawInstanced(3U, 1U, 0U, 0U);
    } else {
        list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(static_cast<unsigned>(Output::ShadowMap)));
        if (technique == Technique::Filtered || technique == Technique::Soft) {
            std::array<float, pass_constant_count> const parameters{options.shadow_filter_scale};
            list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, parameters.data(), 0U);
        }
        scene_.draw(list, camera_culling_, pipelines_.geometry(pipelines_.visibility_pipelines_[static_cast<unsigned>(technique)].Get()));
    }
    Device::transition(list, *targets_.visibility_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_occlusion(ID3D12GraphicsCommandList& list, XMMATRIX const& projection, XMMATRIX const& inverse_view,
                              FrameOptions const& options) const {
    Device::transition(list, *targets_.occlusion_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto const target = rtvs_.cpu(3U);
    list.OMSetRenderTargets(1U, &target, FALSE, nullptr);
    list.ClearRenderTargetView(target, occlusion_background.data(), 0U, nullptr);
    list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(static_cast<unsigned>(Output::Depth)));
    if (options.ray_ambient_occlusion) {
        XMFLOAT4X4 matrix{};
        XMStoreFloat4x4(&matrix, inverse_view);
        list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, &matrix, 0U);
        list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(ray_nodes_srv));
        list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
        list.SetPipelineState(pipelines_.ray_ao_pipeline_.Get());
    } else {
        list.SetGraphicsRootDescriptorTable(3U, srvs_.gpu(static_cast<unsigned>(Output::Normals)));
        XMFLOAT4X4 matrix{};
        XMStoreFloat4x4(&matrix, projection);
        std::array<float, pass_constant_count> const parameters{matrix._11, matrix._22,        matrix._33,
                                                                matrix._43, options.ao_radius, options.ao_intensity};
        list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, parameters.data(), 0U);
        list.SetPipelineState(pipelines_.occlusion_pipeline_.Get());
    }
    list.DrawInstanced(3U, 1U, 0U, 0U);
    Device::transition(list, *targets_.occlusion_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_lighting(ID3D12GraphicsCommandList& list, FrameOptions const& frame, XMMATRIX const& centered_inverse_projection) {
    bool const show_probes = frame.output == Output::ProbeDiffuse;
    bool const fullscreen = frame.software_primary || frame.visibility_buffer;
    auto&      color = show_probes ? *targets_.material_preview_.Get() : *targets_.lighting_.Get();
    Device::transition(list, color, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto const target = rtvs_.cpu(show_probes ? 6U : 1U);
    auto const depth = dsvs_.cpu(2U);
    list.OMSetRenderTargets(1U, &target, FALSE, fullscreen ? nullptr : &depth);
    auto const& background = frame.output == Output::ProbeDiffuse ? empty_background : light_background;
    list.ClearRenderTargetView(target, background.data(), 0U, nullptr);
    if (scene_.has_environment() && frame.output != Output::ProbeDiffuse) {
        list.OMSetRenderTargets(1U, &target, FALSE, nullptr);
        draw_sky(list, centered_inverse_projection);
        list.OMSetRenderTargets(1U, &target, FALSE, fullscreen ? nullptr : &depth);
    }
    list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(static_cast<unsigned>(Output::Visibility)));
    list.SetGraphicsRootDescriptorTable(3U, srvs_.gpu(static_cast<unsigned>(Output::Occlusion)));
    list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(ray_nodes_srv));
    list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
    std::array<std::uint32_t, pass_constant_count> const options{
        frame.ambient_occlusion ? 1U : 0U, frame.technique == Technique::RayTraced && scene_.has_ray_geometry() ? 1U : 0U,
        frame.technique == Technique::Hard ? 0U : 1U, frame.technique == Technique::RayTraced ? 0U : 1U,
        frame.output == Output::ProbeDiffuse ? 1U : 0U};
    list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, options.data(), 0U);
    if (frame.software_primary) {
        list.SetPipelineState(pipelines_.primary_lighting_pipeline_.Get());
        list.DrawInstanced(3U, 1U, 0U, 0U);
        ++lighting_draws_.fullscreen_resolves;
    } else if (frame.visibility_buffer) {
        list.SetPipelineState(pipelines_.visibility_lighting_pipeline_.Get());
        list.DrawInstanced(3U, 1U, 0U, 0U);
        ++lighting_draws_.fullscreen_resolves;
        if (scene_.has_nontriangles()) {
            // Point and line products already own their nearest camera depth.
            // Their exact native raster coverage overwrites the triangle resolve
            // only where that primitive won, without replaying triangle draws.
            list.OMSetRenderTargets(1U, &target, FALSE, &depth);
            scene_.draw(list, camera_culling_, pipelines_.geometry(pipelines_.lighting_pipeline_.Get()), false, true,
                        &lighting_draws_.geometry);
        }
    } else {
        list.SetPipelineState(pipelines_.lighting_pipeline_.Get());
        scene_.draw(list, camera_culling_, pipelines_.geometry(pipelines_.lighting_pipeline_.Get()), false, false,
                    &lighting_draws_.geometry);
    }
    Device::transition(list, color, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_sky(ID3D12GraphicsCommandList& list, XMMATRIX const& centered_inverse_projection) const {
    XMFLOAT4X4 matrix{};
    XMStoreFloat4x4(&matrix, centered_inverse_projection);
    list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, &matrix, 0U);
    list.SetPipelineState(pipelines_.sky_pipeline_.Get());
    list.DrawInstanced(3U, 1U, 0U, 0U);
}

void Renderer::draw_reflections(ID3D12GraphicsCommandList& list, XMMATRIX const& view_projection, bool const hybrid) const {
    Device::transition(list, *targets_.reflections_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto const target = rtvs_.cpu(5U);
    list.OMSetRenderTargets(1U, &target, FALSE, nullptr);
    list.ClearRenderTargetView(target, empty_background.data(), 0U, nullptr);
    list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(static_cast<unsigned>(Output::Depth)));
    list.SetGraphicsRootDescriptorTable(3U, srvs_.gpu(static_cast<unsigned>(Output::Normals)));
    list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(hybrid ? ray_nodes_srv : static_cast<unsigned>(Output::Lighting)));
    if (hybrid) {
        list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
    }
    XMFLOAT4X4 inverse_view_projection{};
    XMStoreFloat4x4(&inverse_view_projection, XMMatrixInverse(nullptr, view_projection));
    list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, &inverse_view_projection, 0U);
    list.SetPipelineState(hybrid ? pipelines_.hybrid_reflections_pipeline_.Get() : pipelines_.reflections_pipeline_.Get());
    list.DrawInstanced(3U, 1U, 0U, 0U);
    Device::transition(list, *targets_.reflections_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_material_preview(ID3D12GraphicsCommandList& list, FrameOptions const& options) const {
    Device::transition(list, *targets_.material_preview_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto const target = rtvs_.cpu(6U);
    auto const depth = dsvs_.cpu(2U);
    list.OMSetRenderTargets(1U, &target, FALSE, options.software_primary ? nullptr : &depth);
    list.ClearRenderTargetView(target, empty_background.data(), 0U, nullptr);
    std::array<std::uint32_t, pass_constant_count> const parameters{static_cast<unsigned>(options.output) -
                                                                    static_cast<unsigned>(Output::BaseColor)};
    list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, parameters.data(), 0U);
    if (options.software_primary) {
        list.SetPipelineState(pipelines_.primary_material_pipeline_.Get());
        list.DrawInstanced(3U, 1U, 0U, 0U);
    } else {
        list.SetPipelineState(pipelines_.material_pipeline_.Get());
        scene_.draw(list, camera_culling_, pipelines_.geometry(pipelines_.material_pipeline_.Get()));
    }
    Device::transition(list, *targets_.material_preview_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                       D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::compose_radiance(ID3D12GraphicsCommandList& list, FramePlan const& plan) const {
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto writable = D3D12_RESOURCE_STATE_RENDER_TARGET;
    bool const     layers = plan.executes(Stage::ViewLayers);
    auto&          opaque = layers ? *targets_.opaque_radiance_.Get() : *targets_.composited_radiance_.Get();
    auto&          composed = *targets_.composited_radiance_.Get();
    Device::transition(list, opaque, sampled, writable);
    auto const target = rtvs_.cpu(layers ? opaque_radiance_rtv : composited_radiance_rtv);
    list.OMSetRenderTargets(1U, &target, FALSE, nullptr);
    list.SetPipelineState(pipelines_.composition_pipeline_.Get());
    list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(static_cast<unsigned>(Output::Lighting)));
    list.SetGraphicsRootDescriptorTable(3U, srvs_.gpu(static_cast<unsigned>(Output::Reflections)));
    std::array<std::uint32_t, pass_constant_count> const options{plan.composite_reflections ? 1U : 0U,
                                                                 std::bit_cast<std::uint32_t>(plan.effective.reflection_strength)};
    list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, options.data(), 0U);
    list.DrawInstanced(3U, 1U, 0U, 0U);
    if (!layers) {
        Device::transition(list, opaque, writable, sampled);
        return;
    }
    Device::transition(list, opaque, writable, D3D12_RESOURCE_STATE_COPY_SOURCE);
    Device::transition(list, composed, sampled, D3D12_RESOURCE_STATE_COPY_DEST);
    list.CopyResource(&composed, &opaque);
    Device::transition(list, composed, D3D12_RESOURCE_STATE_COPY_DEST, sampled);
    Device::transition(list, opaque, D3D12_RESOURCE_STATE_COPY_SOURCE, sampled);
}

void Renderer::draw_view_layers(ID3D12GraphicsCommandList& list, FrameOptions const& options, XMMATRIX const& camera_view) const {
    auto const     layers = scene_.view_layers(camera_view);
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto writable = D3D12_RESOURCE_STATE_RENDER_TARGET;
    Device::transition(list, *targets_.composited_radiance_.Get(), sampled, writable);
    Device::transition(list, *targets_.surface_id_.Get(), sampled, writable);
    std::array const target{rtvs_.cpu(composited_radiance_rtv), rtvs_.cpu(surface_id_rtv)};
    auto             depth = dsvs_.cpu(2U);
    auto*            depth_source = targets_.view_depth_.Get();
    auto             depth_source_state = sampled_depth;
    if (scene_.has_refractive_layers()) {
        // Refraction keeps sampling the immutable opaque depth. Only full-coverage
        // refractive sections write this copy; partial coverage uses section scratch.
        auto& layer_depth = *targets_.view_layer_depth_.Get();
        auto& opaque_depth = *targets_.view_depth_.Get();
        Device::transition(list, opaque_depth, sampled_depth, D3D12_RESOURCE_STATE_COPY_SOURCE);
        Device::transition(list, layer_depth, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_DEST);
        list.CopyResource(&layer_depth, &opaque_depth);
        Device::transition(list, layer_depth, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        Device::transition(list, opaque_depth, D3D12_RESOURCE_STATE_COPY_SOURCE, sampled_depth);
        depth = dsvs_.cpu(view_layer_depth_dsv);
        depth_source = &layer_depth;
        depth_source_state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    }
    list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(static_cast<unsigned>(Output::ShadowMap)));
    list.SetGraphicsRootDescriptorTable(3U, srvs_.gpu(static_cast<unsigned>(Output::Depth)));
    list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(ray_nodes_srv));
    list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
    bool const                                           trace = options.technique == Technique::RayTraced;
    std::array<std::uint32_t, pass_constant_count> const parameters{trace ? 1U : 0U,
                                                                    options.technique == Technique::Soft       ? 2U
                                                                    : options.technique == Technique::Filtered ? 1U
                                                                                                               : 0U,
                                                                    !trace && shadows_.has_local_views() ? 1U : 0U,
                                                                    std::bit_cast<std::uint32_t>(options.shadow_filter_scale)};
    list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, parameters.data(), 0U);
    for (auto const layer : layers) {
        auto* layer_pipeline =
            layer.kind == ViewLayerKind::Refraction ? pipelines_.refractive_layer_pipeline_.Get() : pipelines_.view_layer_pipeline_.Get();
        if (layer.kind == ViewLayerKind::BlendedRefraction) {
            // Partial coverage must not publish occluding depth. Snapshot the
            // current full-coverage depth separately for each refractive section,
            // then shade only its nearest covered surface once.
            list.OMSetRenderTargets(0U, nullptr, FALSE, nullptr);
            auto& section_depth = *targets_.blended_refraction_depth_.Get();
            Device::transition(list, *depth_source, depth_source_state, D3D12_RESOURCE_STATE_COPY_SOURCE);
            Device::transition(list, section_depth, D3D12_RESOURCE_STATE_DEPTH_WRITE, D3D12_RESOURCE_STATE_COPY_DEST);
            list.CopyResource(&section_depth, depth_source);
            Device::transition(list, *depth_source, D3D12_RESOURCE_STATE_COPY_SOURCE, depth_source_state);
            Device::transition(list, section_depth, D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_DEPTH_WRITE);
            auto const section_dsv = dsvs_.cpu(blended_refraction_depth_dsv);
            list.OMSetRenderTargets(0U, nullptr, FALSE, &section_dsv);
            list.SetPipelineState(pipelines_.blended_refraction_depth_pipeline_.Get());
            scene_.draw_view_layer(list, layer.row, pipelines_.geometry(pipelines_.blended_refraction_depth_pipeline_.Get()));
            list.OMSetRenderTargets(graphics::d3d_uint<target.size()>(), target.data(), FALSE, &section_dsv);
            list.SetPipelineState(pipelines_.blended_refraction_pipeline_.Get());
            layer_pipeline = pipelines_.blended_refraction_pipeline_.Get();
        } else {
            list.OMSetRenderTargets(graphics::d3d_uint<target.size()>(), target.data(), FALSE, &depth);
            list.SetPipelineState(layer.kind == ViewLayerKind::Refraction ? pipelines_.refractive_layer_pipeline_.Get()
                                                                          : pipelines_.view_layer_pipeline_.Get());
        }
        scene_.draw_view_layer(list, layer.row, pipelines_.geometry(layer_pipeline));
    }
    Device::transition(list, *targets_.composited_radiance_.Get(), writable, sampled);
    Device::transition(list, *targets_.surface_id_.Get(), writable, sampled);
}

void Renderer::draw_preview(ID3D12GraphicsCommandList& list, FramePlan const& plan, PreviewInputs const& inputs, Bounds const* selection,
                            std::span<OverlayTriangle const> const overlay, PreviewLayer const layer) const {
    auto const& options = plan.effective;
    bool const  available = plan.available();
    auto const  output = options.output;
    auto*       image = layer == PreviewLayer::Scene     ? targets_.hudless_preview_.Get()
                        : layer == PreviewLayer::Overlay ? targets_.overlay_preview_.Get()
                                                         : targets_.preview_.Get();
    auto const  index = layer == PreviewLayer::Scene ? hudless_preview_rtv : layer == PreviewLayer::Overlay ? overlay_preview_rtv : 2U;
    Device::transition(list, *image, PreviewTexture::state, D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto const target = rtvs_.cpu(index);
    list.OMSetRenderTargets(1U, &target, FALSE, nullptr);
    list.ClearRenderTargetView(target, (layer == PreviewLayer::Overlay ? empty_background : preview_background).data(), 0U, nullptr);
    if (available && output == Output::ShadowMap) {
        unsigned const side = std::min(targets_.display_width_, targets_.display_height_);
        viewport(list, side, side, (targets_.display_width_ - side) / 2U, (targets_.display_height_ - side) / 2U);
    }
    if (available && layer != PreviewLayer::Overlay) {
        list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        auto const index = static_cast<unsigned>(output);
        list.SetPipelineState(pipelines_.preview_pipeline_.Get());
        list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(inputs.source));
        list.SetGraphicsRootDescriptorTable(3U, srvs_.gpu(static_cast<unsigned>(Output::Reflections)));
        PreviewConstants const constants{.mode = outputs[index].preview_mode,
                                         .exposure_ev = options.exposure_ev,
                                         .reflections = 0U,
                                         .camera_near = inputs.near_distance_m,
                                         .camera_far = inputs.far_distance_m,
                                         .reflection_strength = options.reflection_strength};
        list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, &constants, 0U);
        list.DrawInstanced(3U, 1U, 0U, 0U);
    }
    if (available && selection != nullptr && output != Output::ShadowMap && layer != PreviewLayer::Scene) {
        std::array const bounds{selection->min.x, selection->min.y, selection->min.z, 0.0F,
                                selection->max.x, selection->max.y, selection->max.z, 0.0F};
        list.SetPipelineState(pipelines_.outline_pipeline_.Get());
        list.SetGraphicsRoot32BitConstants(2U, graphics::d3d_uint<bounds.size()>(), bounds.data(), 0U);
        list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_LINELIST);
        list.DrawInstanced(24U, 1U, 0U, 0U);
    }
    if (output != Output::ShadowMap && layer != PreviewLayer::Scene) {
        draw_viewport_overlay(list, pipelines_.overlay_pipeline_.Get(), overlay);
    }
    Device::transition(list, *image, D3D12_RESOURCE_STATE_RENDER_TARGET, PreviewTexture::state);
}

std::vector<std::uint8_t> Renderer::capture() {
    if (!last_plan_.executes(Stage::Preview)) {
        throw std::logic_error("Draw a frame before capturing its preview.");
    }
    return graphics_.read_rgba(*targets_.preview_.Get(), PreviewTexture::state);
}

std::vector<unsigned> Renderer::capture_culling_counts() {
    if (!camera_culling_) {
        throw std::logic_error("The current frame did not execute GPU camera culling.");
    }
    return scene_.capture_culling_counts();
}

SurfaceIdImage Renderer::capture_surface_ids() {
    if (!last_plan_.executes(Stage::Surface)) {
        throw std::logic_error("The current frame has no surface IDs.");
    }
    auto const     bytes = graphics_.read_texture_2d(*targets_.surface_id_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    SurfaceIdImage result{.width = targets_.width_,
                          .height = targets_.height_,
                          .pixels = std::vector<scene::EntityId>(static_cast<std::size_t>(targets_.width_) * targets_.height_)};
    // R32G32_UINT stores low/high words in little-endian order on the Win64 target.
    static_assert(std::endian::native == std::endian::little);
    auto pixels = std::as_writable_bytes(std::span(result.pixels));
    if (pixels.size() != bytes.size()) {
        throw std::runtime_error("Surface ID readback size does not match the render target.");
    }
    static_cast<void>(std::ranges::copy(std::as_bytes(std::span(bytes)), pixels.begin()));
    return result;
}

platform::LinearImage Renderer::capture_linear(Output const output) {
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    if (output == Output::Lighting && last_plan_.executes(Stage::Upscaling))
        return graphics::read_hdr_texture(graphics_, *fsr_.output(), sampled);
    if (output == Output::Normals) {
        if (!last_plan_.executes(Stage::Surface)) {
            throw std::logic_error("The current frame has no surface normals.");
        }
        // Preserve signed world-space XYZ and linear roughness W. The display
        // preview remaps normals into RGB and cannot serve as a numeric oracle.
        return graphics::read_hdr_texture(graphics_, *targets_.normals_.Get(), sampled);
    }
    if (output == Output::MotionVectors) {
        if (!last_plan_.executes(Stage::Surface)) {
            throw std::logic_error("The current frame has no motion vectors.");
        }
        return graphics::read_hdr_texture(graphics_, *targets_.motion_.Get(), sampled);
    }
    if ((output == Output::PathReference || output == Output::Lighting) && last_plan_.pass(Stage::Reference).required) {
        if (auto* image = history_.resolved_path()) {
            return graphics::read_hdr_texture(graphics_, *image, sampled);
        }
    }
    if (auto const& lighting = last_plan_.pass(Stage::Lighting);
        output == Output::ProbeDiffuse && lighting.execute && includes(lighting.writes, FrameProduct::ProbeDiffuse)) {
        return graphics::read_hdr_texture(graphics_, *targets_.material_preview_.Get(), sampled);
    }
    if (auto const& lighting = last_plan_.pass(Stage::Lighting);
        output == Output::Lighting && lighting.execute && includes(lighting.writes, FrameProduct::Lighting)) {
        auto* image = history_.resolved_temporal();
        auto& current = last_plan_.executes(Stage::Composition) ? *targets_.composited_radiance_.Get() : *targets_.lighting_.Get();
        return graphics::read_hdr_texture(graphics_, image != nullptr ? *image : current, sampled);
    }
    throw std::invalid_argument("No scene-linear capture is available for this output.");
}
} // namespace tajs::renderer
