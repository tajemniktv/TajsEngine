#include "engine/renderer/geometry/geometry_inventory.h"
#include <ranges>
#include "engine/renderer/frame/renderer.h"
#include "engine/renderer/frame/capture_refinement.h"
#include "engine/renderer/diagnostics/gpu_detail.h"
#include "engine/renderer/diagnostics/radiance_outputs.h"
#include "engine/renderer/diagnostics/geometry_queries.h"
#include "engine/renderer/frame/frame_layout.h"
#include "engine/renderer/emitters/lights.h"

#include "engine/graphics/memory/hdr_texture.h"
#include "engine/graphics/resources/resource.h"
#include "engine/graphics/commands/barriers.h"
#include "engine/graphics/diagnostics/gpu_markers.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/graphics/memory/residency.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/scene/render_settings.h"

#include "engine/assets/mesh_detail.h"
#include <algorithm>
#include <bit>
#include <cmath>
#include <deque>
#include <limits>
#include <mutex>
#include <numbers>
#include <stdexcept>
#include <utility>
#include <unordered_map>
#include <type_traits>

namespace tajs::renderer {
struct ClusterPreview {
    using Entry = std::array<unsigned, 2>;
    std::uint64_t                          revision;
    Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
    // The first entries map source rows to shared, sorted cluster ranges.
    // Remaining entries hold exclusive end triangles and height above leaves.
    std::vector<Entry> table;

    ClusterPreview(std::uint64_t rev, std::span<SceneInstance const> rows) : revision(rev), table(std::max<std::size_t>(rows.size(), 1)) {
        std::unordered_map<assets::ClusteredMesh const*, Entry> ranges;
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto const* mesh = rows[i].mesh_clusters.get();
            if (!mesh || mesh->clusters.empty())
                continue;
            auto [it, inserted] = ranges.try_emplace(mesh);
            if (inserted) {
                auto const count = mesh->clusters.size();
                if (count > UINT32_MAX - table.size())
                    throw std::length_error("Cluster preview exceeds address range.");
                auto const first = static_cast<unsigned>(table.size());
                table.resize(first + count);
                it->second = {first, static_cast<unsigned>(count)};
                for (std::size_t j = 0; j < count; ++j) {
                    auto const& cluster = mesh->clusters[j];
                    auto&       entry = table[first + j];
                    entry[0] = (cluster.first_index + cluster.index_count) / 3U;
                    if (cluster.parent != ~0U) {
                        if (cluster.parent <= j || cluster.parent >= count)
                            throw std::logic_error("Invalid cluster parent.");
                        auto& height = table[first + cluster.parent][1];
                        height = std::max(height, entry[1] + 1U);
                    }
                }
            }
            table[i] = it->second;
        }
        // Sibling pages are separate instance runs. Seed each upper parent
        // from the resident page roots before propagating heights upward.
        for (std::size_t i = 0; i < rows.size(); ++i) {
            auto const* carrier = rows[i].mesh_clusters.get();
            if (!carrier || !carrier->forest_pages)
                continue;
            auto next = i + 1;
            while (next < rows.size() && rows[next].mesh_clusters.get() == carrier)
                ++next;
            auto const placements = next - i;
            auto const first = table[i][0] + table[i][1] - carrier->ancestor_count;
            if (carrier->forest_pages > (rows.size() - i) / placements)
                throw std::logic_error("Incomplete cluster preview forest.");
            for (unsigned p = 0; p < carrier->forest_pages; ++p) {
                auto const  row = i + p * placements;
                auto const& page = *rows[row].mesh_clusters;
                if (page.page_parent == ~0U)
                    continue;
                auto& height = table.at(first + page.page_parent)[1];
                for (unsigned j = 0; j < table[row][1] - page.ancestor_count; ++j)
                    if (page.clusters[j].parent == ~0U)
                        height = std::max(height, table[table[row][0] + j][1] + 1U);
            }
            for (unsigned j = table[i][1] - carrier->ancestor_count; j < table[i][1]; ++j) {
                auto const parent = carrier->clusters[j].parent;
                if (parent == ~0U)
                    continue;
                auto& height = table[table[i][0] + parent][1];
                height = std::max(height, table[table[i][0] + j][1] + 1U);
            }
            i += placements * carrier->forest_pages - 1;
        }
    }

    Entry lookup(unsigned row, unsigned primitive) const {
        auto const [first, count] = table[row];
        if (!count)
            return {};
        auto const begin = table.begin() + first;
        auto const it = std::upper_bound(begin, begin + count, primitive, [](unsigned p, Entry const& e) { return p < e[0]; });
        if (it == begin + count)
            throw std::logic_error("Triangle outside published clusters.");
        return {static_cast<unsigned>(it - begin) + 1U, (*it)[1]};
    }
};

struct RendererDiagnosticState {
    unsigned                                                next_phase = 0;
    diagnostics::Tick                                       batch_ticks = 0;
    std::uint64_t                                           batch_ns = 0;
    std::optional<double>                                   batch_ms;
    std::deque<std::shared_ptr<CompletedRenderFrame const>> frames;
    PathPhaseTiming                                         path_timing;
};
namespace {
using namespace DirectX;
using namespace frame_layout;
using graphics::check;
using graphics::Device;
using scene::Bounds;
using scene::Camera;

// A 0.266 degree angular radius. At this scale the disc subtends pi*r²
// steradians, which converts its direct illuminance to camera radiance.
constexpr float solar_disc_angular_radius_rad = 0.00465F;
constexpr float solar_disc_solid_angle_sr = std::numbers::pi_v<float> * solar_disc_angular_radius_rad * solar_disc_angular_radius_rad;

std::mutex                                              completed_history_mutex;
std::deque<std::shared_ptr<CompletedRenderFrame const>> completed_history;
std::uint64_t                                           completion_sequence = 0;

bool groupable(scene::EvaluatedStaticMeshSection const& row) {
    auto const surface = geometry_surface(row);
    return row.mesh && row.mesh->topology == assets::MeshTopology::Triangles && (surface == "opaque" || surface == "masked") &&
           !row.mesh->deformation_active;
}

// First appearance determines the bins. Preserve order within each bin
// and keep a source-to-physical map independent of mesh pointer lifetime.
void publish_mesh_choices(scene::RenderWorldSnapshot& world, MeshLodSelection& selection, bool gpu_geometry) {
    apply_mesh_lods(world, selection.choices);
    auto& rows = world.sections;
    if (selection.layout) {
        for (auto [a, b] : selection.layout->swaps)
            std::swap(rows[a], rows[b]);
        return;
    }
    if (selection.choices.empty())
        return;
    if (rows.size() > std::numeric_limits<unsigned>::max())
        throw std::length_error("Geometry row layout exceeds the instance address range.");
    auto layout = std::make_shared<GeometryRowLayout>();
    layout->grouped = gpu_geometry;
    layout->offsets.reserve(selection.choices.size() + 1);
    layout->offsets.push_back(0);
    for (auto const& choice : selection.choices) {
        layout->offsets.push_back(layout->offsets.back() + static_cast<unsigned>(choice.row_count()));
    }
    auto& destination = layout->destinations;
    destination.reserve(rows.size());
    if (gpu_geometry && rows.size() > 1) {
        std::unordered_map<assets::MeshAsset const*, unsigned> camera, casters;
        std::vector<unsigned>                                  starts;
        for (auto const& row : rows) {
            auto group = static_cast<unsigned>(starts.size());
            if (groupable(row)) {
                auto& bins = row.readers.camera ? camera : casters;
                group = bins.try_emplace(row.mesh.get(), group).first->second;
            }
            if (group == starts.size())
                starts.push_back(0);
            ++starts[group];
            destination.push_back(group);
        }
        unsigned offset = 0;
        for (auto& count : starts)
            offset += std::exchange(count, offset);
        for (auto& index : destination)
            index = starts[index]++;
        if (starts.size() != rows.size()) {
            auto permutation = destination;
            for (unsigned i = 0; i < rows.size(); ++i) {
                while (permutation[i] != i) {
                    auto const target = permutation[i];
                    layout->swaps.emplace_back(i, target);
                    std::swap(rows[i], rows[target]);
                    std::swap(permutation[i], permutation[target]);
                }
            }
        }
    } else {
        for (unsigned i = 0; i < rows.size(); ++i)
            destination.push_back(i);
    }
    if (world.animation_layout) {
        auto sources = world.animation_layout->dynamic_sections;
        std::ranges::sort(sources);
        if ((!sources.empty() && sources.back() >= selection.choices.size()) || std::ranges::adjacent_find(sources) != sources.end())
            throw std::invalid_argument("Invalid animation source rows.");
        for (auto source : world.animation_layout->dynamic_sections) {
            auto const slots = layout->rows(source);
            layout->dynamic_rows.insert(layout->dynamic_rows.end(), slots.begin(), slots.end());
        }
        // Preserve the publisher's source order even for unsorted animation
        // layouts. Resolve the scatter once, while constructing the row layout.
        layout->dynamic_slots = layout->dynamic_rows;
        std::ranges::sort(layout->dynamic_rows);
        for (auto& slot : layout->dynamic_slots)
            slot = static_cast<unsigned>(std::ranges::lower_bound(layout->dynamic_rows, slot) - layout->dynamic_rows.begin());
    }
    selection.layout = std::move(layout);
}

std::uint64_t camera_identity(Camera const& camera) {
    // Hash each semantic component, never object padding or a transient pointer.
    std::array const floats{camera.position.x,
                            camera.position.y,
                            camera.position.z,
                            camera.yaw,
                            camera.pitch,
                            camera.roll,
                            camera.near_distance_m,
                            camera.far_distance_m,
                            camera.vertical_fov_degrees,
                            camera.aspect_ratio,
                            camera.orthographic_width_m,
                            camera.orthographic_height_m,
                            camera.medium_absorption.x,
                            camera.medium_absorption.y,
                            camera.medium_absorption.z,
                            camera.medium_scattering.x,
                            camera.medium_scattering.y,
                            camera.medium_scattering.z,
                            camera.medium_anisotropy};
    std::uint64_t    hash = 14695981039346656037ULL;
    auto             mix = [&](std::uint32_t word) {
        for (unsigned shift = 0; shift < 32; shift += 8) {
            hash ^= (word >> shift) & 255U;
            hash *= 1099511628211ULL;
        }
    };
    for (float value : floats)
        mix(std::bit_cast<std::uint32_t>(value));
    mix(static_cast<std::uint32_t>(camera.projection_kind));
    mix(camera.reflected_y ? 1U : 0U);
    return hash == 0 ? 1 : hash;
}

constexpr unsigned shadow_filter_mode(Technique technique) {
    return technique == Technique::ContactHardening ? 2U : technique == Technique::Filtered ? 1U : 0U;
}

bool same_secondary_direct(FrameOptions const& a, FrameOptions const& b) {
    // The GPU lookup key already includes the hit, direction, bias and shadow policy.
    return a.direct_diffuse == b.direct_diffuse && a.direct_specular == b.direct_specular && a.transmission == b.transmission;
}

bool same_reflection_inputs(FrameOptions const& current, FrameOptions const& previous) {
    if (current.specular_indirect != previous.specular_indirect)
        return false;
    // World-only reflection hits read surface guides, secondary shading and
    // camera extinction. AO, shadow maps and camera-visible emission are downstream.
    return current.primary_visibility == previous.primary_visibility && current.reflection_range == previous.reflection_range &&
           same_secondary_direct(current, previous) && (current.technique == Technique::Off) == (previous.technique == Technique::Off) &&
           current.participating_media == previous.participating_media && current.environment_lighting == previous.environment_lighting &&
           (!current.environment_lighting ||
            (current.diffuse_indirect == scene::DiffuseIndirect::Off) == (previous.diffuse_indirect == scene::DiffuseIndirect::Off));
}

std::uint64_t settings_identity(FramePlan const& plan, bool instrumented, bool detailed) {
    std::uint64_t hash = 14695981039346656037ULL;
    auto          mix = [&](auto value) {
        std::uint32_t word;
        if constexpr (std::is_same_v<decltype(value), float>)
            word = std::bit_cast<std::uint32_t>(value);
        else
            word = static_cast<std::uint32_t>(value);
        for (unsigned shift = 0; shift < 32; shift += 8) {
            hash ^= (word >> shift) & 255U;
            hash *= 1099511628211ULL;
        }
    };
    mix(plan.trace_local_shadows);
    for (auto const* options : {&plan.requested, &plan.effective}) {
        auto const& o = *options;
        mix(o.technique);
        mix(o.output);
        mix(o.ambient_occlusion);
        mix(o.ray_ambient_occlusion);
        mix(o.specular_indirect);
        mix(o.contribution_mask());
        mix(o.temporal_antialiasing);
        mix(o.exposure_ev);
        mix(o.eye_adaptation);
        mix(o.light_half_life_s);
        mix(o.dark_half_life_s);
        mix(o.low_light_desaturation);
        mix(o.ao_radius);
        mix(o.ao_intensity);
        mix(o.ray_ao_sample_mask);
        mix(o.reflection_range);
        mix(o.shadow_filter_scale);
        mix(o.paged_local_shadows);
        mix(o.geometry_detail);
        mix(o.shadow_updates);
        mix(o.indirect_work);
        mix(o.shadow_update_budget);
        mix(o.directional_shadow_pages);
        mix(o.reproject_light_proposals);
        mix(o.indirect_ray_budget);
        mix(o.indirect_debug);
        mix(o.debug_light);
        mix(o.gpu_frustum_culling);
        mix(o.gpu_occlusion_culling);
        mix(o.depth_prediction);
        mix(o.light_selection);
        mix(o.secondary.entries);
        mix(o.secondary.measure);
        mix(o.secondary.reduce_normals);
        mix(o.gpu_shadow_culling);
        mix(o.wave_culling);
        mix(o.static_mesh_lod_error_pixels);
        mix(o.path_mesh_error_m);
        mix(o.mesh_cluster_culling);
        mix(o.gpu_geometry);
        mix(o.match_camera_geometry);
        mix(o.mesh_page_budget_kib);
        mix(o.recover_mesh_detail);
        mix(o.geometry_detail_commands);
        mix(o.material_mip_upload_kib);
        mix(o.reference_samples);
        mix(o.continuous_reference);
        mix(o.reference_bounces);
        mix(o.path_seed);
        mix(o.path_width);
        mix(o.path_height);
        mix(o.path_scale);
        mix(o.path_restart_at_target);
        mix(o.reference_samples_per_frame);
        mix(o.path_complete_updates);
        mix(o.path_budget.submission_slots);
        mix(o.path_budget.scattering_slots);
        mix(o.path_budget.minimum_slots);
        mix(o.path_budget.light_weight);
        mix(o.path_budget.dead_band);
        mix(o.path_budget.shrink_limit);
        mix(o.path_budget.growth_limit);
        mix(o.path_progressive_preview);
        mix(o.path_wavefront);
        mix(o.path_phase_target_ms);
        mix(o.reference_denoise);
        mix(o.mesh_light_sampling);
        mix(o.spectral_absorption);
        mix(static_cast<unsigned>(o.direct_light_sampling));
        mix(o.diffuse_indirect);
        mix(o.ssil_radius);
        mix(o.ssil_strength);
        mix(o.probe_spacing);
        mix(o.probe_radius);
        mix(o.probe_strength);
        mix(o.software_primary());
        mix(o.path_transport);
        mix(o.probe_updates_per_frame);
        mix(o.fsr_quality);
        mix(o.fsr_sharpness);
        mix(o.frame_generation);
        mix(o.ray_geometry_mode);
        mix(o.ray_build.build);
        mix(o.ray_build.traversal);
        mix(o.ray_build.asynchronous);
        mix(o.ray_build.instance_build);
        mix(o.ray_build.instance_rebuild_percent);
        mix(o.ray_build.split_triangles);
        mix(o.ray_build.gpu_binary);
        mix(o.ray_build.share_indexed_triangles);
    }
    for (auto const* choice :
         {&plan.output_producer, &plan.visibility, &plan.occlusion, &plan.specular, &plan.diffuse, &plan.primary, &plan.reconstruction}) {
        mix(choice->requested);
        mix(choice->effective);
        mix(choice->fallback);
    }
    mix(plan.integrates_paths());
    mix(plan.shared_surfaces);
    mix(plan.guide_mask());
    mix(plan.effective.split_material_resolve);
    mix(plan.complex_path_transport);
    mix(plan.thin_path_transport);
    mix(plan.path_uses_surface());
    mix(instrumented);
    if (detailed)
        mix(detailed);
    if (instrumented && plan.effective.shadow_receiver) {
        mix(0x53524447U);
    }
    return hash == 0 ? 1 : hash;
}

struct FrameConstants {
    XMFLOAT4X4                    view_projection;
    XMFLOAT4X4                    light_view_projection;
    XMFLOAT4                      direction_to_light;
    XMFLOAT4                      camera_position;
    float                         reflection_distance;
    std::uint32_t                 material_descriptor_base = 0;
    std::uint32_t                 material_sampler_base = 0;
    std::uint32_t                 composable_controls = 0;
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
    XMFLOAT4                      sky_sun_direction;
    XMFLOAT4                      sky_sun_radiance;
    XMFLOAT4                      sky_moon_direction_phase;
    XMFLOAT4                      sky_moon_radiance;
    XMFLOAT4                      sky_cloud_controls;
    XMFLOAT4                      sky_night_controls;
    XMFLOAT4                      aerial_controls;
    XMFLOAT4                      height_fog_controls;
    LocalShadowCoverage           local_shadow_coverage;
    XMFLOAT4                      sky_medium;
    XMFLOAT4                      sky_ground;
    XMFLOAT4                      sky_solar_flux;
    XMFLOAT4                      sky_lunar_flux;
    XMUINT4                       indirect_work;
};

static_assert(offsetof(FrameConstants, composable_controls) == 172U);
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
static_assert(offsetof(FrameConstants, sky_sun_direction) == 704U);
static_assert(offsetof(FrameConstants, sky_sun_radiance) == 720U);
static_assert(offsetof(FrameConstants, sky_moon_direction_phase) == 736U);
static_assert(offsetof(FrameConstants, sky_moon_radiance) == 752U);
static_assert(offsetof(FrameConstants, sky_cloud_controls) == 768U);
static_assert(offsetof(FrameConstants, sky_night_controls) == 784U);
static_assert(offsetof(FrameConstants, aerial_controls) == 800U);
static_assert(offsetof(FrameConstants, height_fog_controls) == 816U);
static_assert(offsetof(FrameConstants, local_shadow_coverage) == 832U);
static_assert(offsetof(FrameConstants, indirect_work) == 1152U);
static_assert(sizeof(FrameConstants) == 1168U);
constexpr std::size_t frame_alignment{D3D12_CONSTANT_BUFFER_DATA_PLACEMENT_ALIGNMENT};
static_assert(std::has_single_bit(frame_alignment));
constexpr auto frame_alignment_mask = frame_alignment - 1U;
void set_environment_constants(FrameConstants& frame, scene::EvaluatedEnvironment const& environment, bool has_texture) {
    auto const& atmosphere = environment.atmosphere;
    frame.aerial_controls = {atmosphere.aerial_strength, atmosphere.rayleigh_density, atmosphere.mie_density,
                             atmosphere.observer_altitude_m};
    frame.height_fog_controls = {atmosphere.fog_density_per_m, atmosphere.fog_base_height_m, atmosphere.fog_height_falloff_m,
                                 atmosphere.fog_range_m};
    float const yaw = XMConvertToRadians(environment.yaw_degrees);
    frame.environment_controls = {std::cos(yaw), std::sin(yaw), environment.strength, has_texture ? 1.0F : 0.0F};
    auto const& orientation = environment.world_to_environment;
    frame.environment_rotation = {orientation[0], orientation[1], orientation[2], orientation[3]};
    if (auto const& image_based = environment.image_based; has_texture && image_based) {
        frame.environment_controls.w = 2.F;
        for (std::size_t index = 0; index < image_based->irradiance.size(); ++index) {
            auto const coefficient = image_based->irradiance[index];
            frame.environment_irradiance[index] = {coefficient.x, coefficient.y, coefficient.z, 0};
        }
    }
    if (environment.sky) {
        auto const& sky = *environment.sky;
        auto const& celestial = *environment.celestial;
        auto const& sun = celestial.sun;
        frame.environment_controls.w = 3.F;
        frame.aerial_controls = {atmosphere.aerial_strength, sky.rayleigh_density, sky.mie_density, sky.observer_altitude_m};
        float const altitude = celestial.sun_altitude_sine;
        frame.sky_medium = {sky.mie_anisotropy, sky.ozone_density, sky.multiple_scattering ? 1.F : 0.F, altitude};
        frame.sky_ground = {sky.ground_albedo[0], sky.ground_albedo[1], sky.ground_albedo[2], 0.F};
        auto const solar = photometric_rgb({sun.color[0], sun.color[1], sun.color[2]}, sun.illuminance);
        frame.sky_solar_flux = {solar.x, solar.y, solar.z, 0.F};
        auto const solar_illuminance = celestial.sun_direct_illuminance;
        auto const solar_radiance =
            photometric_rgb({sun.color[0], sun.color[1], sun.color[2]}, solar_illuminance / solar_disc_solid_angle_sr);
        frame.sky_sun_direction = {sun.direction[0], sun.direction[1], sun.direction[2], 0.0F};
        frame.sky_sun_radiance = {solar_radiance.x, solar_radiance.y, solar_radiance.z, 0.0F};
        frame.sky_cloud_controls = {sky.cloud_coverage, sky.cloud_height_m, sky.observer_altitude_m,
                                    assets::procedural_cloud_drift(sky.cloud_drift_mps, celestial.elapsed_hours)};
        frame.sky_night_controls = {0.0F, sky.star_strength, 1.0F, 1.0F};
        auto const& moon = celestial.moon;
        auto const  moon_flux = photometric_rgb({moon.color[0], moon.color[1], moon.color[2]}, moon.illuminance);
        frame.sky_lunar_flux = {moon_flux.x, moon_flux.y, moon_flux.z, 0.F};
        auto const moon_phase = celestial.moon_phase;
        auto const moon_peak = 18.0F * celestial.moon_direct_illuminance / std::max(0.06F, moon_phase);
        auto const lunar = photometric_rgb({moon.color[0], moon.color[1], moon.color[2]}, moon_peak);
        frame.sky_moon_direction_phase = {moon.direction[0], moon.direction[1], moon.direction[2], moon_phase};
        frame.sky_moon_radiance = {lunar.x, lunar.y, lunar.z, 0.0F};
        frame.sky_night_controls.x = assets::procedural_night_weight(altitude);
        frame.sky_night_controls.w = std::exp2(sky.night_exposure_ev * frame.sky_night_controls.x);
    }
}

constexpr auto frame_buffer_bytes = (sizeof(FrameConstants) + frame_alignment_mask) & ~frame_alignment_mask;

struct PreviewConstants {
    std::uint32_t                  mode = 0U;
    float                          exposure_ev = 0.0F;
    std::uint32_t                  eye_adaptation = 0U;
    float                          camera_near = 0.0F;
    float                          camera_far = 0.0F;
    float                          low_light_desaturation = 0.0F;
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
    auto const scope = gpu_detail(list, [&] { return std::format("Viewport overlay ({} triangles)", overlay.size()); });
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

void complete_render_frame(std::shared_ptr<CompletedRenderFrame> frame, std::shared_ptr<GpuDetails> const& details,
                           std::shared_ptr<graphics::GpuTimestamps> const& timestamps, std::shared_ptr<RayCounters> const& ray_counters,
                           std::shared_ptr<DiagnosticBuffer> const& receiver, std::shared_ptr<RendererDiagnosticState> const& destination,
                           graphics::SubmissionSnapshot const& submission) {
    frame->submission = submission;
    frame->recording_id = submission.recording_id;
    frame->submission_id = submission.submission_id;
    frame->fence_value = submission.fence_value;
    frame->completed_ns = submission.completed_ns;
    frame->status = submission.complete() && submission.error == graphics::SubmissionError::None ? diagnostics::Status::Valid
                    : submission.phase == graphics::SubmissionPhase::Canceled                    ? diagnostics::Status::Canceled
                                                                                                 : diagnostics::Status::Error;
    if (submission.complete()) {
        try {
            frame->gpu = timestamps->read_result(submission.calibration);
        } catch (...) {
            frame->gpu.status = diagnostics::Status::Error;
        }
    } else {
        frame->gpu.status = frame->status;
    }
    if (details && frame->status == diagnostics::Status::Valid) {
        try {
            details->publish(*frame);
        } catch (...) {
            frame->details_truncated = true;
        }
    }
    if (receiver && frame->status == diagnostics::Status::Valid) {
        try {
            ShadowReceiverSample sample{};
            receiver->read_into(std::as_writable_bytes(std::span(&sample, 1)));
            frame->shadow_receiver = sample;
        } catch (...) {
            frame->shadow_receiver.reset();
        }
    }
    if (ray_counters) {
        if (submission.complete()) {
            try {
                frame->ray_counters = ray_counters->read();
                if (frame->plan.ray_counter_stage() == Stage::Reflections && frame->ray_counters.status == diagnostics::Status::Valid) {
                    auto& work = frame->plan.indirect;
                    work.reflection_requests = frame->ray_counters.values[reflection_request_counter];
                    work.reflection_queries = frame->ray_counters.values[reflection_query_counter];
                }
            } catch (...) {
                frame->ray_counters.status = diagnostics::Status::Error;
            }
        } else
            frame->ray_counters.status = frame->status;
        for (unsigned index = 0; index < ray_counter_count; ++index) {
            auto counter = diagnostics::make_event(diagnostics::EventKind::Counter, diagnostics::Category::Render, ray_counter_names[index],
                                                   "Instrumented software shader; not a baseline timing or hardware counter");
            counter.frame_id = frame->frame_id;
            counter.related_id = submission.submission_id;
            counter.value = frame->ray_counters.values[index];
            counter.status = frame->ray_counters.status;
            diagnostics::set_unit(counter, "count");
            static_cast<void>(diagnostics::record(counter));
        }
    }
    if (frame->path_phase_count > 1U) {
        auto event = diagnostics::make_event(diagnostics::EventKind::Counter, diagnostics::Category::Render, "Path.PhasePixelSamples",
                                             "Scheduled pixel samples in this submission");
        event.frame_id = frame->frame_id;
        event.related_id = submission.submission_id;
        event.value = static_cast<double>(frame->workload.pixel_samples);
        event.payload[0] = frame->path_phase;
        event.payload[1] = frame->path_phase_count;
        event.status = frame->status;
        diagnostics::set_unit(event, "count");
        static_cast<void>(diagnostics::record(event));
    }
    frame->gpu.intervals.resize(stages.size(), frame->gpu.status);
    frame->gpu.milliseconds.resize(stages.size());
    for (unsigned index = 0; index < stages.size(); ++index) {
        if (!frame->plan.passes[index].execute) {
            frame->gpu.intervals[index] =
                frame->plan.passes[index].required ? diagnostics::Status::Cached : diagnostics::Status::NotRecorded;
            frame->gpu.milliseconds[index] = 0;
        }
        auto const valid = frame->gpu.intervals[index] == diagnostics::Status::Valid;
        frame->timings.available[index] = valid;
        frame->timings.milliseconds[index] = valid ? frame->gpu.milliseconds[index] : 0;
        auto event =
            diagnostics::make_event(diagnostics::EventKind::GpuPass, diagnostics::Category::Render, stages[index].key, frame->integrator);
        event.frame_id = frame->frame_id;
        event.related_id = submission.submission_id;
        event.status = frame->gpu.intervals[index];
        event.value = frame->timings.milliseconds[index];
        diagnostics::set_unit(event, "ms");
        event.payload[2] = frame->gpu.frequency;
        event.payload[3] = submission.queue_id;
        if (frame->gpu.ticks.size() > index + 1U) {
            event.payload[0] = frame->gpu.ticks[index];
            event.payload[1] = frame->gpu.ticks[index + 1U];
        }
        static_cast<void>(diagnostics::record(event));
    }
    // Keep only the newest measured interactive phase. A cached fractional
    // update, disabled timestamps or a canceled submission supplies no timing.
    if (!frame->detailed_gpu && frame->status == diagnostics::Status::Valid && frame->path_timing_generation &&
        frame->timings.measured(Stage::Reference) &&
        (!frame->plan.executes(Stage::PathResolve) || frame->timings.measured(Stage::PathResolve)) && frame->workload.pixel_samples &&
        frame->frame_id > destination->path_timing.frame) {
        destination->path_timing = {frame->path_timing_generation, frame->frame_id,
                                    frame->workload.pixel_samples * frame->plan.effective.reference_bounces,
                                    frame->timings.stage(Stage::Reference) + frame->timings.stage(Stage::PathResolve)};
    }
    diagnostics::FrameSummary summary;
    summary.id = frame->frame_id;
    summary.view_id = frame->context.view_id;
    summary.host_id = frame->context.host_id;
    summary.update_id = frame->context.update_id;
    summary.project_generation = frame->context.project_generation;
    summary.renderer_id = frame->renderer_id;
    summary.recording_id = frame->recording_id;
    summary.submission_id = frame->submission_id;
    summary.fence_value = frame->fence_value;
    summary.scene_image_id = frame->frame_id;
    summary.settings_revision = frame->context.settings_revision;
    summary.render_settings_identity = frame->render_settings_identity;
    summary.scene_revision = frame->scene_revision;
    summary.camera_revision = frame->context.camera_revision;
    summary.begin = frame->record_begin_ticks;
    summary.end = frame->record_end_ticks;
    summary.kind = diagnostics::FrameKind::Scene;
    summary.status = frame->status;
    summary.gpu_status = frame->gpu.status;
    summary.cpu_elapsed_ms = diagnostics::milliseconds(summary.begin, summary.end);
    summary.gpu_elapsed_ms = frame->submission_gpu_ms().value_or(0.0);
    summary.width = frame->render_width;
    summary.height = frame->render_height;
    summary.sample_begin = frame->path_sample_begin;
    summary.sample_end = frame->path_samples_total;
    auto const label =
        std::string("Scene.") + frame->integrator +
        ((frame->detailed_gpu || frame->ray_counters.instrumented || frame->plan.effective.shadow_receiver) ? ".instrumented" : "");
    std::copy_n(label.begin(), std::min(label.size(), summary.label.size() - 1), summary.label.begin());
    record_publication_retired(*frame);
    static_cast<void>(diagnostics::record(summary));
    // Keep per-list recorder evidence and adaptive feedback above. Only
    // the final list produces a new image for viewport consumers.
    if (frame->display_batch) {
        if (frame->path_phase == 0) {
            destination->next_phase = 0;
            destination->batch_ticks = frame->record_begin_ticks;
            destination->batch_ns = frame->record_begin_ns;
            destination->batch_ms = 0.;
        }
        auto const ms = frame->submission_gpu_ms();
        if (destination->next_phase != frame->path_phase || !ms)
            destination->batch_ms.reset();
        else if (destination->batch_ms)
            *destination->batch_ms += *ms;
        destination->next_phase = frame->path_phase + 1U;
        frame->batch_begin_ticks = destination->batch_ticks;
        frame->batch_begin_ns = destination->batch_ns;
        if (destination->next_phase == frame->path_phase_count)
            frame->batch_gpu_ms = destination->batch_ms;
    }
    bool const intermediate = frame->display_batch && frame->path_phase + 1U < frame->path_phase_count;
    if (!intermediate && !destination->frames.empty())
        frame->measure_cadence(*destination->frames.back());
    {
        std::lock_guard lock(completed_history_mutex);
        frame->completion_sequence = ++completion_sequence;
        completed_history.push_back(frame);
        if (completed_history.size() > 512)
            completed_history.pop_front();
    }
    if (intermediate)
        return;
    destination->frames.push_back(std::move(frame));
    constexpr std::size_t history_capacity = 256;
    if (destination->frames.size() > history_capacity)
        destination->frames.pop_front();
}
} // namespace

std::vector<std::shared_ptr<CompletedRenderFrame const>> completed_diagnostics_history(std::uint64_t after_completion) {
    std::lock_guard                                          lock(completed_history_mutex);
    std::vector<std::shared_ptr<CompletedRenderFrame const>> result;
    for (auto const& frame : completed_history)
        if (frame->completion_sequence > after_completion)
            result.push_back(frame);
    return result;
}

Renderer::Renderer(Device& graphics, std::filesystem::path const& assets, std::shared_ptr<RenderResources> resources,
                   RendererLifetime const lifetime, scene::RayGeometryMode ray_geometry_mode, scene::RayBuildSettings ray_build)
    : graphics_(graphics), diagnostic_state_(std::make_shared<RendererDiagnosticState>()),
      resources_(resources_for(graphics, std::move(resources))), lifetime_(lifetime),
      rtvs_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, frame_rtv_count),
      dsvs_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_DSV, frame_dsv_count),
      srvs_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
            material_texture_srv + MaterialTextures::slot_count + geometry_descriptor_count + ray_geometry_descriptor_count,
            D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE, nullptr, graphics::CommandQueue::slot_count,
            graphics.capabilities().gpu_descriptor_copy),
      material_samplers_(graphics.native(), D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER, material_sampler_count,
                         D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE),
      scene_(*resources_, assets, srvs_, ray_geometry_mode, ray_build), shadows_(graphics, dsvs_, srvs_),
      pipelines_(*resources_, assets, material_samplers_), targets_{graphics, rtvs_, dsvs_, srvs_}, depth_pyramid_(graphics, assets),
      probes_{graphics, rtvs_, srvs_}, history_(graphics, rtvs_, srvs_), fsr_(graphics, assets, srvs_, fsr_output_srv),
      eye_adaptation_(graphics, assets, srvs_) {
    TAJS_PROFILE_SCOPE_CATEGORY("Renderer.Initialize", diagnostics::Category::Startup);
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

void Renderer::set_viewport_focused(bool focused) {
    // Another group of render resources can have taken device focus.
    graphics::set_residency_focus(graphics_.native(), diagnostics_id_, focused);
    if ((resources_->focused_view_ == this) == focused) {
        return;
    }
    resources_->focused_view_ = focused ? this : nullptr;
    resources_->focused_pages_.clear();
}

Renderer::~Renderer() {
    graphics::publish_residency_demand(graphics_.native(), diagnostics_id_, {});
    set_viewport_focused(false);
    TAJS_PROFILE_SCOPE_CATEGORY("Renderer.Destroy", diagnostics::Category::Render);
    if (lifetime_ == RendererLifetime::SubmissionOwned) {
        return;
    }
    try {
        graphics_.wait_idle();
    } catch (...) {
        // Explicit shutdown reports validation errors. Destruction cannot throw.
    }
}

Renderer::FrameSlot::FrameSlot(Device& device)
    : timestamps(std::make_shared<graphics::GpuTimestamps>(device, static_cast<unsigned>(Stage::Count))),
      constants(graphics::create_buffer(device.native(), frame_buffer_bytes, D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                        L"Frame constants", graphics::MemorySubsystem::FrameTargets)),
      preview_constants(graphics::create_buffer(device.native(), frame_buffer_bytes, D3D12_HEAP_TYPE_UPLOAD,
                                                D3D12_RESOURCE_STATE_GENERIC_READ, L"Display and overlay constants",
                                                graphics::MemorySubsystem::FrameTargets)) {}

void Renderer::collect_diagnostics() {
    graphics_.collect_diagnostics();
    if (auto latest = latest_completed_frame())
        timings_ = latest->timings;
}

std::shared_ptr<CompletedRenderFrame const> Renderer::latest_completed_frame() const {
    return diagnostic_state_->frames.empty() ? nullptr : diagnostic_state_->frames.back();
}

std::vector<std::shared_ptr<CompletedRenderFrame const>> Renderer::diagnostics_history(std::uint64_t after_frame) const {
    std::vector<std::shared_ptr<CompletedRenderFrame const>> result;
    for (auto const& frame : diagnostic_state_->frames)
        if (frame->frame_id > after_frame)
            result.push_back(frame);
    return result;
}

SceneUploadStats Renderer::set_world(scene::RenderWorldSnapshot world, bool const ray_queries) {
    // Low-level world updates carry no new view request. Keep the last
    // requested LOD until prepare can select pages for the next camera.
    auto publication = world_requirements(world, last_plan_.requested);
    publication.ray_scene = ray_queries;
    return stage_world(std::move(world), last_plan_.requested, publication, false);
}

FramePublication world_requirements(scene::RenderWorldSnapshot const& world, FrameOptions const& frame) {
    // Only transmission-only receivers require inspecting the evaluated materials.
    bool const back =
        frame.transmission && !frame.direct_diffuse && !frame.direct_specular && RenderScene::has_back_receiver(world.sections);
    return frame_publication(frame, back, std::ranges::any_of(world.lights, [](auto const& light) { return light.properties.shadows; }));
}

SceneUploadStats Renderer::set_capture_world(scene::RenderWorldSnapshot world, std::span<FrameOptions const> frames, bool allow_rays) {
    if (frames.empty()) {
        throw std::invalid_argument("Capture publication requires at least one frame.");
    }
    auto publication = world_requirements(world, frames.front());
    publication.ray_scene = allow_rays && (publication.ray_scene || std::ranges::any_of(frames.subspan(1), [&](auto const& frame) {
                                               return world_requirements(world, frame).ray_scene;
                                           }));
    return stage_world(std::move(world), frames.front(), publication, false);
}

InteractiveWorld PosePublisher::capture(scene::RenderWorldSnapshot const& world) {
    auto const& layout = world.animation_layout;
    if (!layout || world.particle_batch || world.cell_source || layout->dynamic_sections.size() >= world.sections.size()) {
        base_.reset();
        return InteractiveWorld(world);
    }
    if (!base_ || base_->animation_layout != layout || base_->sections.size() != world.sections.size()) {
        auto next = std::make_shared<scene::RenderWorldSnapshot>();
        next->animation_layout = layout;
        next->sections = world.sections;
        for (auto i : layout->dynamic_sections)
            next->sections.at(i) = {};
        base_ = std::move(next);
    }
    InteractiveWorld input(scene::RenderWorldSnapshot{});
    input.base_ = base_;
    auto& pose = input.world_;
    pose.animation_layout = layout;
    pose.camera = world.camera;
    pose.camera_entity = world.camera_entity;
    pose.environment = world.environment;
    pose.bounds = world.bounds;
    pose.lights = world.lights;
    pose.terrain_cell_proxies = world.terrain_cell_proxies;
    pose.excluded_cells = world.excluded_cells;
    pose.proxy_cells = world.proxy_cells;
    pose.resident_proxy_bytes = world.resident_proxy_bytes;
    pose.resident_terrain_bytes = world.resident_terrain_bytes;
    pose.resident_cell_bytes = world.resident_cell_bytes;
    pose.resident_cell_count = world.resident_cell_count;
    pose.sections.reserve(layout->dynamic_sections.size());
    for (auto i : layout->dynamic_sections)
        pose.sections.push_back(world.sections.at(i));
    return input;
}

void InteractiveWorld::expand(scene::RenderWorldSnapshot& world_, scene::RenderWorldSnapshot const& base) {
    auto dynamic = std::move(world_.sections);
    world_.sections = base.sections;
    std::size_t n = 0;
    for (auto i : world_.animation_layout->dynamic_sections)
        world_.sections.at(i) = std::move(dynamic.at(n++));
}

SceneUploadStats Renderer::publish_interactive(InteractiveWorld input, FrameOptions const& frame) {
    // Transmission-only resource admission must see static receivers too.
    if (input.base_ && frame.transmission && !frame.direct_diffuse && !frame.direct_specular) {
        InteractiveWorld::expand(input.world_, *input.base_);
        input.base_.reset();
    }
    if (!input.base_)
        return set_interactive_world(std::move(input.world_), frame);
    auto const publication = world_requirements(input.world_, frame);
    return stage_world(std::move(input.world_), frame, publication, true, input.base_.get());
}

SceneUploadStats Renderer::set_interactive_world(scene::RenderWorldSnapshot world, FrameOptions const& frame) {
    auto const publication = world_requirements(world, frame);
    return stage_world(std::move(world), frame, publication, true);
}

namespace {
PageFeedback::Pose page_pose(Camera const& eye) { return {eye.yaw, eye.pitch, eye.roll, eye.position.x, eye.position.y, eye.position.z}; }

// Delayed requests are hints for optional detail. The current draw still
// tests the current frustum against a complete resident cut. Permit a
// bounded sequence of walk/pan steps, never a single larger camera jump.
bool tracking_step(Camera const& a, Camera const& b) {
    return std::hypot(a.position.x - b.position.x, a.position.y - b.position.y, a.position.z - b.position.z) <= .05F &&
           std::abs(a.yaw - b.yaw) + std::abs(a.pitch - b.pitch) + std::abs(a.roll - b.roll) <= .035F;
}

bool pose_independent(MeshLodStatus const& status) {
    // When every placement routes to source geometry there is no CPU
    // detail decision for a new pose. Terrain and pending cooks still
    // invalidate independently, as do lens and settings changes.
    return status.resident_instances || status.paging.fully_resident || (!status.eligible_sections && !status.paging.pending_sources);
}

MeshLodWindow selection_window(Camera const& camera, unsigned width, unsigned height, FrameOptions const& detail,
                               MeshLodSelection const& selection, bool shadow_maps) {
    return {camera,
            width,
            height,
            detail.static_mesh_lod_error_pixels,
            detail.mesh_page_budget_kib,
            uses_mesh_clusters(detail),
            detail.gpu_geometry,
            shadow_maps,
            pose_independent(selection.status),
            detail.path_mesh_error_m,
            detail.recover_mesh_detail,
            detail.match_camera_geometry};
}
} // namespace

void Renderer::accept_mesh_selection(MeshLodSelection&& selection) {
    auto const& old = mesh_selection_.feedback;
    if (old && old != selection.feedback && old->unresolved) {
        ++page_demand_.superseded;
    }
    page_demand_.cpu_requests += selection.status.paging.cpu_requests;
    page_demand_.gpu_requests += selection.status.paging.gpu_requests;
    mesh_selection_ = std::move(selection);
}

SceneUploadStats Renderer::stage_world(scene::RenderWorldSnapshot world, FrameOptions const& request, FramePublication publication,
                                       bool interactive, scene::RenderWorldSnapshot const* base) {
    TAJS_PROFILE_SCOPE_CATEGORY("Renderer.SetWorld", diagnostics::Category::Scene);
    // Capture batches and explicit low-level updates need their ray inputs
    // ready even when the interactive request allows background preparation.
    if (!interactive)
        publication.defer_rays = false;
    auto options = resolve_work_limits(request);
    options.gpu_geometry &= publication.permits_camera_cut();
    auto const&       layout = mesh_selection_.layout;
    MeshReaderRequest readers{publication.ray_scene, publication.directional_casters || publication.local_casters,
                              interactive ? graphics::residency_pressure(graphics_.native(), diagnostics_id_)
                                          : graphics::ResidencyPressure{}};
    auto const        source_count = base ? base->sections.size() : world.sections.size();
    auto const        pose_rows =
        world.animation_layout ? std::span<std::size_t const>(world.animation_layout->dynamic_sections) : std::span<std::size_t const>{};
    auto const source_index = [&](std::size_t n) { return base ? n : pose_rows[n]; };
    // A pose cannot change static rows within an AnimationLayout. Reuse an
    // resident cut while each source retains its routing and projected error scale.
    bool const reusable =
        interactive && interactive_world_ && options.gpu_geometry && !options.path_mesh_error_m && world.animation_layout && lod_source_ &&
        world.animation_layout == lod_source_->animation_layout && layout && layout->grouped && !terrain_layout_.size() &&
        !world.particle_batch && !world.cell_source && source_count == mesh_selection_.choices.size() && mesh_window_ &&
        mesh_window_->view_independent &&
        mesh_window_->covers(world.camera, targets_.display_width_, targets_.display_height_, options, readers.shadow_maps) &&
        publication.ray_scene == lod_ray_queries_ && !mesh_transfers_pending_ && !mesh_selection_.retry_admission &&
        !mesh_selection_.status.paging.pending_sources && !mesh_selection_.feedback && !mesh_cache_.cooks_ready() &&

        std::ranges::all_of(std::views::iota(std::size_t{}, pose_rows.size()), [&](auto n) {
            auto const  i = pose_rows[n];
            auto const& old = lod_source_->sections.at(i);
            auto const& row = world.sections.at(source_index(n));
            if (row.material.displacement_steps > 0 || geometry_contract(old) != geometry_contract(row))
                return false;
            auto const&     choice = mesh_selection_.choices[i];
            GeometryRouting before, after;
            bool const      candidate = mesh_lod_candidate(old, &before);
            if (candidate != mesh_lod_candidate(row, &after) || before.preselected != after.preselected ||
                before.material != after.material || row.terrain_lods || row.mesh != old.mesh || row.mesh.get() != choice.source ||
                row.surface_key() != choice.key || row.membership() != old.membership() || groupable(row) != groupable(old) ||
                layout->rows(i).size() != choice.row_count())
                return false;
            if (!candidate)
                return !choice.mesh && !choice.pages && !choice.retains_source();
            // Page error thresholds are shared at the maximum placement
            // scale. A change can affect every instance of the source.
            return row.casts_shadows == old.casts_shadows && (row.material.alpha_cutoff > 0.F) == (old.material.alpha_cutoff > 0.F) &&
                   geometry_transform_scale(XMLoadFloat4x4(&row.transform)) == geometry_transform_scale(XMLoadFloat4x4(&old.transform));
        });
    if (reusable) {
        auto source_rows = std::move(world.sections);
        auto source = world;
        // A pose contains only the changed physical rows, in publication
        // order. The resident static table stays in RenderScene.
        world.sections.resize(layout->dynamic_rows.size());
        std::size_t next_slot = 0;
        for (std::size_t n = 0; n < pose_rows.size(); ++n) {
            auto const i = pose_rows[n];
            auto&      current = source_rows[source_index(n)];
            current.animation_source_row = 0;
            auto const destinations = layout->rows(i);
            for (std::size_t j = 0; j < destinations.size(); ++j) {
                auto& row = world.sections.at(layout->dynamic_slots.at(next_slot++));
                row = current;
                mesh_selection_.choices[i].apply_row(row, j);
            }
        }
        MeshLodSelection recycled;
        recycled.layout = layout;
        recycled.status.pose_reused = true;
        recycled.status.demand = readers.demand(options);
        auto const stats = publish_world(std::move(world), recycled.status.demand->rays.active(), publication.defer_rays,
                                         publication.mip_upload_kib ? request.material_cpu_budget_mib : 0U, &recycled);
        source.sections = std::move(lod_source_->sections);
        for (std::size_t n = 0; n < pose_rows.size(); ++n)
            source.sections[pose_rows[n]] = std::move(source_rows[source_index(n)]);
        lod_source_ = std::move(source);
        displacement_status_ = {};
        defer_rays_ = publication.defer_rays;
        mesh_selection_.status.pose_reused = true;
        return stats;
    }
    if (base)
        InteractiveWorld::expand(world, *base);
    auto const displacement = displacement_cache_.apply(world);
    // Count evaluated sources before page expansion. A stable
    // animation layout guarantees that only the dynamic rows can change.
    bool const same_sources = geometry_sources_ && world.animation_layout && lod_source_ &&
                              world.animation_layout == lod_source_->animation_layout && !world.particle_batch &&
                              world.sections.size() == lod_source_->sections.size() &&
                              std::ranges::all_of(world.animation_layout->dynamic_sections, [&](auto i) {
                                  return geometry_contract(world.sections.at(i)) == geometry_contract(lod_source_->sections.at(i));
                              });
    auto       inventory = same_sources ? geometry_sources_ : std::make_shared<GeometryInventory>(world);
    if (displacement.requested_sections || world.particle_batch || world.cell_source)
        world.animation_layout.reset();
    if (world.animation_layout) {
        for (std::size_t i = 0; i < world.sections.size(); ++i)
            world.sections[i].animation_source_row = static_cast<unsigned>(i + 1);
        for (auto i : world.animation_layout->dynamic_sections)
            world.sections.at(i).animation_source_row = 0;
    }
    bool                                      patch_source = false;
    std::optional<scene::RenderWorldSnapshot> source;
    TerrainLodLayout                          terrain_layout(world);
    auto selection = terrain_layout.select(world, world.camera, targets_.display_width_, targets_.display_height_,
                                           options.output == Output::PathReference);
    readers.terrain_levels = selection.levels;
    auto meshes =
        mesh_cache_.select(world, world.camera, targets_.display_width_, targets_.display_height_, options, mesh_selection_.choices,
                           (interactive || options.gpu_geometry) ? MeshLodWindow::turn_radians : 0.F, interactive, readers);
    if (!meshes.choices.empty() || terrain_layout.size()) {
        patch_source = world.animation_layout && lod_source_ && lod_source_->animation_layout == world.animation_layout &&
                       lod_source_->sections.size() == world.sections.size();
        if (patch_source) {
            // Keep the accepted LOD source intact until publication succeeds. Stage
            // metadata and only the rows that can differ before page expansion.
            auto rows = std::move(world.sections);
            source = world;
            world.sections = std::move(rows);
            source->sections.clear();
            source->sections.reserve(world.animation_layout->dynamic_sections.size());
            for (auto i : world.animation_layout->dynamic_sections)
                source->sections.push_back(world.sections[i]);
        } else {
            source = world;
        }
        if (patch_source && mesh_selection_.layout && mesh_selection_.layout->grouped == options.gpu_geometry &&
            selection.levels == terrain_levels_ && meshes.choices == mesh_selection_.choices &&
            std::ranges::all_of(world.animation_layout->dynamic_sections, [&](auto i) {
                auto const& old = lod_source_->sections[i];
                auto const& next = world.sections[i];
                // An identity permutation already preserves every interface
                // in source order. A material edit cannot invalidate that order.
                return old.readers == next.readers && (mesh_selection_.layout->swaps.empty() || groupable(old) == groupable(next));
            }))
            meshes.layout = mesh_selection_.layout;
        terrain_layout.apply(world, selection.levels);
        publish_mesh_choices(world, meshes, options.gpu_geometry);
    }
    auto const stats = publish_world(std::move(world), meshes.status.demand->rays.active(), publication.defer_rays,
                                     interactive && publication.mip_upload_kib ? request.material_cpu_budget_mib : 0U,
                                     meshes.layout && meshes.layout == mesh_selection_.layout ? &meshes : nullptr);
    geometry_sources_ = std::move(inventory);
    mesh_window_.reset();
    if (interactive_world_ && !interactive) {
        graphics::publish_residency_demand(graphics_.native(), diagnostics_id_, {});
        if (resources_->focused_view_ == this)
            resources_->focused_pages_.clear();
    }
    interactive_world_ = interactive;
    if (patch_source) {
        auto        rows = std::move(lod_source_->sections);
        std::size_t next = 0;
        for (auto i : source->animation_layout->dynamic_sections)
            rows[i] = std::move(source->sections[next++]);
        source->sections = std::move(rows);
    }
    lod_source_ = std::move(source);
    terrain_layout_ = std::move(terrain_layout);
    displacement_status_ = displacement;
    terrain_levels_ = std::move(selection.levels);
    terrain_lod_status_ = selection.status;
    accept_mesh_selection(std::move(meshes));
    mesh_cache_.retire_unused();
    // An animated pose already selected its resident geometry here. prepare()
    // still checks camera coverage, terrain changes, admission and completed cooks.
    if (patch_source && interactive && !mesh_selection_.feedback && needs_mesh_lods(options) && pose_independent(mesh_selection_.status)) {
        mesh_window_ = selection_window(lod_source_->camera, targets_.display_width_, targets_.display_height_, options, mesh_selection_,
                                        readers.shadow_maps);
    }
    mesh_transfers_pending_ = !mesh_selection_.uploads.empty();
    lod_ray_queries_ = publication.ray_scene;
    defer_rays_ = publication.defer_rays;
    return stats;
}

SceneUploadStats Renderer::publish_world(scene::RenderWorldSnapshot world, bool const ray_queries, bool defer_rays, unsigned stream_cpu_mib,
                                         MeshLodSelection* stable_selection) {
    TAJS_PROFILE_SCOPE_CATEGORY("Renderer.PublishWorld", diagnostics::Category::Scene);
    bool const was_pending = scene_.ray_build_pending();
    auto const publication = scene_.publish(std::move(world), ray_queries, shadows_, defer_rays, stream_cpu_mib, stable_selection);
    if (was_pending != scene_.ray_build_pending()) {
        history_.scene_changed(true);
        fsr_.invalidate(true);
        probes_.invalidate();
    }
    return accept_publication(publication);
}

SceneUploadStats Renderer::accept_publication(ScenePublication const& publication) {
    if (publication.radiance_changed || publication.temporal_changed) {
        history_.scene_changed(publication.temporal_changed);
        fsr_.invalidate(publication.temporal_changed);
    }
    auto const revision = world_revision();
    if (published_world_.source_revision != revision.revision || published_world_.world_id != revision.world) {
        published_world_ = {revision.world, diagnostics_id_, revision.revision, diagnostics::next_id()};
        diagnostics::record_publication(published_world_, diagnostics::PublicationStage::Accepted);
    }
    ++scene_revision_;
    scene_upload_stats_ = publication.stats;
    pending_geometry_updates_.accept(publication.stats.ray_atlas_update, publication.stats.ray_pose_atlas_update);
    return publication.stats;
}

void Renderer::resize(unsigned const width, unsigned const height) {
    TAJS_PROFILE_SCOPE_CATEGORY("Renderer.Resize", diagnostics::Category::Render);
    if (width == targets_.display_width_ && height == targets_.display_height_)
        return;
    if (targets_.resize(width, height)) {
        depth_pyramid_.reset();
        history_.resize(width, height);
        reset_surface_history();
        last_plan_ = {};
    }
}

void Renderer::prepare(Camera const& camera, FrameOptions const& requested) {
    TAJS_PROFILE_SCOPE_CATEGORY("Renderer.Prepare", diagnostics::Category::Render);
    mesh_selection_.status.paging.preparation = {};
    if (targets_.display_width_ == 0U || targets_.display_height_ == 0U)
        return;
    auto       detail = resolve_work_limits(requested);
    auto const publication =
        frame_publication(requested, scene_.has_back_transmission(), shadows_.has_shadow_casting_sun() || scene_.has_local_shadow_lights());
    if (scene_.has_gpu_particles() && publication.ray_scene) {
        static_cast<void>(stage_world(scene_.snapshot_for_lods(camera), requested, publication, false));
    }
    bool const focused = resources_->focused_view_ == this;
    auto const pressure =
        interactive_world_ ? graphics::residency_pressure(graphics_.native(), diagnostics_id_) : graphics::ResidencyPressure{};

    bool const yield_mips = pressure.yield(graphics::MemorySubsystem::Materials);
    detail.gpu_geometry &= publication.permits_camera_cut();
    MeshReaderRequest readers{lod_ray_queries_, publication.directional_casters || publication.local_casters, pressure};
    auto const        demand_for_view = readers.demand(detail);
    auto const        camera_request = demand_for_view.camera;
    // Source-only views retain one immutable row set. The active readers
    // can change without rewriting that set or losing authored eligibility.
    if (!lod_source_ && !needs_mesh_lods(detail))
        mesh_selection_.status.demand = demand_for_view;
    bool const yield_pages = camera_request.yield_detail(pressure);
    auto const mip_budget = interactive_world_ && !lod_ray_queries_ ? publication.mip_upload_kib : 0U;
    if (!lod_source_ && needs_mesh_lods(detail) && scene_.has_instances()) {
        lod_source_ = scene_.snapshot_for_lods(camera);
        terrain_layout_ = TerrainLodLayout(*lod_source_);
        terrain_levels_.resize(terrain_layout_.size());
    }
    auto const& feedback = mesh_selection_.feedback;
    auto        demand_camera = camera;
    bool        retain_table = false;
    if (mesh_window_) {
        // A payload ceiling changes funding, never the requested screen
        // error. All other view and publication inputs still have to agree.
        auto compatible = *mesh_window_;
        compatible.budget_kib = detail.mesh_page_budget_kib;
        bool const tracking = feedback && feedback->pose && feedback->continuous &&
                              page_frame_ - feedback->issued_frame <= PageFeedback::max_age_frames && tracking_step(last_camera_, camera);
        // The cut anchor can already lag by one batch. During continuous
        // motion check each recorded step and the age of the new batch.
        if (tracking)
            compatible.view_independent = true;
        bool const covered = compatible.covers(camera, targets_.display_width_, targets_.display_height_, detail, readers.shadow_maps);
        bool const moved = page_pose(camera) != page_pose(mesh_window_->camera);
        retain_table = covered && feedback && !mesh_cache_.cooks_ready();
        if (retain_table && feedback->unresolved && !feedback->pending && !feedback->ready) {
            ++page_demand_.invalid;
            feedback->unresolved = false;
        }
        bool refresh = false;
        if (retain_table && feedback->ready && feedback->pose) {
            auto const age = page_frame_ - feedback->issued_frame;
            // Bound motion from the issuing pose as well as the cut anchor.
            // Opposite edges of one turn window can be two windows apart.
            auto const& pose = *feedback->pose;
            compatible.camera.yaw = pose[0];
            compatible.camera.pitch = pose[1];
            compatible.camera.roll = pose[2];
            compatible.camera.position = {pose[3], pose[4], pose[5]};
            compatible.view_independent = false;
            bool const close =
                tracking || compatible.covers(camera, targets_.display_width_, targets_.display_height_, detail, readers.shadow_maps);
            if (age > PageFeedback::max_age_frames || !close) {
                if (feedback->unresolved) {
                    ++page_demand_.expired;
                    feedback->unresolved = false;
                }
                feedback->ready = false;
                feedback->pose.reset();
            } else if (feedback->unresolved || pose == page_pose(camera)) {
                readers.feedback = feedback.get();
                demand_camera = compatible.camera;
                refresh = feedback->unresolved && (moved || pose != page_pose(mesh_window_->camera));
            }
        }
        if (!covered || detail.mesh_page_budget_kib != mesh_window_->budget_kib || refresh ||
            (moved && ((feedback && feedback->unavailable) || mesh_selection_.status.paging.feedback_overflow))) {
            mesh_window_.reset();
        }
    }
    if (lod_source_ && mesh_window_ && !mesh_transfers_pending_) {
        mesh_selection_.uploads.clear();
        auto& paging = mesh_selection_.status.paging;
        paging.uploads = paging.loads = paging.staging_bytes = paging.cook_hits = paging.live_reuses = paging.recycled_buffers = 0;
    }
    // Terrain needs its own per-frame screen error check. A stationary
    // terrain cut must not force a new static mesh selection or ray scene.
    std::optional<TerrainLodSelection> terrain;
    if (lod_source_ && mesh_window_ && terrain_lod_status_.chunks) {
        terrain = terrain_layout_.select(*lod_source_, camera, targets_.display_width_, targets_.display_height_,
                                         requested.output == Output::PathReference);
        terrain_lod_status_ = terrain->status;
    }
    // While the next answer is in flight the existing cut remains valid.
    // A denied page alone must not restart CPU prediction on every frame.
    bool const  retry = mesh_selection_.retry_admission && !(retain_table && feedback->pending);
    auto const& current = mesh_selection_.status;
    bool const  dense_priority_changed =
        current.resident_instances &&
        (yield_pages ? current.replacement_bytes != 0 : current.paging.fallback == MeshPageFallback::ResidencyPriority);
    if (lod_source_ && (!mesh_window_ || retry || mesh_cache_.cooks_ready() || dense_priority_changed ||
                        (yield_pages && current.paging.resident) || (terrain && terrain->levels != terrain_levels_))) {
        auto const selection_begin = diagnostics::now();
        // A publication can carry distinct camera and fixed-reader cuts.
        auto selection = terrain ? std::move(*terrain)
                                 : terrain_layout_.select(*lod_source_, camera, targets_.display_width_, targets_.display_height_,
                                                          requested.output == Output::PathReference);
        // Retry transient resource pressure against the same bounded view.
        // Fixed page/row caps cannot recover by republishing every frame.
        auto const& selection_camera = mesh_window_ ? mesh_window_->camera : camera;
        readers.terrain_levels = selection.levels;
        auto meshes = mesh_cache_.select(
            *lod_source_, selection_camera, targets_.display_width_, targets_.display_height_, detail, mesh_selection_.choices,
            (interactive_world_ || detail.gpu_geometry) ? MeshLodWindow::turn_radians : 0.F, interactive_world_, readers);
        auto const selection_end = diagnostics::now();
        auto&      timings = meshes.status.paging.preparation;
        timings.select_ms = diagnostics::milliseconds(selection_begin, selection_end);
        bool const changed = selection.levels != terrain_levels_ || meshes.choices != mesh_selection_.choices;
        if (changed) {
            std::optional<ScenePublication> patch;
            if (detail.gpu_geometry && selection.levels == terrain_levels_ && !meshes.status.paging.pending_sources &&
                !mesh_selection_.status.paging.pending_sources && !lod_source_->particle_batch) {
                patch = scene_.replace_pages(mesh_selection_.choices, meshes.choices, shadows_, camera.near_distance_m);
            }
            if (patch) {
                accept_publication(*patch);
                timings.page_patch = true;
                timings.publish_ms = diagnostics::milliseconds(selection_end, diagnostics::now());
            } else {
                auto world = *lod_source_;
                world.camera = camera;
                terrain_layout_.apply(world, selection.levels);
                publish_mesh_choices(world, meshes, detail.gpu_geometry);
                auto const assembled = diagnostics::now();
                timings.assemble_ms = diagnostics::milliseconds(selection_end, assembled);
                static_cast<void>(publish_world(std::move(world), meshes.status.demand->rays.active(),
                                                defer_rays_ && publication.defer_rays,
                                                mip_budget ? requested.material_cpu_budget_mib : 0U));
                timings.publish_ms = diagnostics::milliseconds(assembled, diagnostics::now());
            }
            terrain_levels_ = std::move(selection.levels);
        }
        // A Scene can publish the selected pages before draw preparation.
        // Preserve that transfer once, even across repeated prepare calls.
        if (mesh_transfers_pending_ && meshes.uploads.empty() && meshes.choices == mesh_selection_.choices) {
            meshes.uploads = std::move(mesh_selection_.uploads);
            auto const& pending = mesh_selection_.status.paging;
            meshes.status.paging.loads = pending.loads;
            meshes.status.paging.cook_hits = pending.cook_hits;
            meshes.status.paging.live_reuses = pending.live_reuses;
            meshes.status.paging.recycled_buffers = pending.recycled_buffers;
            meshes.status.paging.uploads = pending.uploads;
            meshes.status.paging.staging_bytes = pending.staging_bytes;
        }
        mesh_transfers_pending_ = !meshes.uploads.empty();
        terrain_lod_status_ = selection.status;
        // An unchanged selection or accepted page patch preserves all slots.
        if (!meshes.layout && !meshes.choices.empty())
            meshes.layout = mesh_selection_.layout;
        // Retrying denied demand at a fixed pose must not allocate a new
        // readback and issue the same query every frame.
        if (readers.feedback) {
            auto const age = page_frame_ - feedback->issued_frame;
            meshes.status.paging.feedback_age_frames = static_cast<unsigned>(age);
            if (feedback->unresolved) {
                ++page_demand_.accepted;
                page_demand_.age_frames += age;
                page_demand_.maximum_age_frames = std::max(page_demand_.maximum_age_frames, age);
                feedback->unresolved = false;
            }
        }
        if (retain_table && !feedback->unavailable && meshes.feedback && !changed) {
            meshes.feedback = feedback;
        }
        meshes.status.paging.feedback_refresh = readers.feedback != nullptr;
        accept_mesh_selection(std::move(meshes));
        mesh_cache_.retire_unused();
        // Terrain still evaluates its own screen error every frame.
        if ((interactive_world_ || detail.gpu_geometry) && !mesh_window_ && needs_mesh_lods(detail)) {
            // The next completion still has to refresh a camera that
            // stopped moving while its older request was in flight.
            mesh_window_ = selection_window(demand_camera, targets_.display_width_, targets_.display_height_, detail, mesh_selection_,
                                            readers.shadow_maps);
        } else if (mesh_window_) {
            mesh_window_->view_independent = pose_independent(mesh_selection_.status);
        }
        if (selection.status.chunks == 0 && !needs_mesh_lods(detail)) {
            lod_source_.reset();
            terrain_layout_ = {};
            terrain_levels_.clear();
        }
    }
    if (scene_.ray_build_pending()) {
        bool const wait = publication.ray_scene && !publication.defer_rays;
        if (scene_.complete_ray_builds(wait, scene_upload_stats_)) {
            ++scene_revision_;
            pending_geometry_updates_.accept(scene_upload_stats_.ray_atlas_update, scene_upload_stats_.ray_pose_atlas_update);
            history_.scene_changed(true);
            fsr_.invalidate(true);
            probes_.invalidate();
        }
    }
    static_cast<void>(fsr_.prepare(targets_.display_width_, targets_.display_height_, camera, requested));
    auto const& status = fsr_.status();
    if (targets_.resize(status.render_width, status.render_height, status.display_width, status.display_height)) {
        depth_pyramid_.reset();
        history_.resize(status.render_width, status.render_height);
        reset_surface_history();
        last_plan_ = {};
    }
    if (scene_.update_material_mips(camera, targets_.width_, targets_.height_, mip_budget, requested.material_gpu_budget_mib,
                                    requested.material_cpu_budget_mib, yield_mips)) {
        secondary_.reset();
        history_.scene_changed(true);
        fsr_.invalidate(true);
        probes_.invalidate();
    }
    // Report only this reader's outstanding demand. Required allocations,
    // local quality limits and completed requests make no eviction claim.
    graphics::ResidencyDemand demand;
    if (interactive_world_ && graphics_.optional_resources_enabled()) {
        auto const& mips = material_mips();
        if (!yield_pages)
            demand.request(camera_request.priority_group, mesh_selection_.shortfall);
        if (!yield_mips)
            demand.request(graphics::MemorySubsystem::Materials,
                           mips.memory_pressure && mips.deferred ? graphics::ResidencyShortfall::Device : mips.shortfall);
    }
    graphics::publish_residency_demand(graphics_.native(), diagnostics_id_, demand);
    bool const needs_page_space = demand.device.any() || demand.subsystem[static_cast<std::size_t>(camera_request.priority_group)];
    if (needs_page_space)
        resources_->retired_page_.reset();
    if (focused) {
        auto& protected_pages = resources_->focused_pages_;
        protected_pages.clear();
        if (needs_page_space && !yield_pages) {
            MeshPageSet const* previous = nullptr;
            for (auto const& choice : mesh_selection_.choices) {
                if (choice.pages && choice.pages.get() != previous) {
                    previous = choice.pages.get();
                    for (auto const& page : *choice.pages) {
                        if (!page->pinned) {
                            protected_pages.insert(page->generation);
                        }
                    }
                }
            }
        }
    }
}

FrameAvailability Renderer::availability(Camera const& camera, FrameOptions const& requested) const {
    // Check the raster candidate even for a software request. The planner
    // can require it when rays are unavailable or Reference has native lines.
    auto raster = requested;
    raster.primary_visibility = scene::PrimaryVisibility::Raster;
    bool const atlas =
        raster.needs_triangle_decode(scene_.has_nontriangles()) && (requested.output != Output::PathReference || scene_.has_nontriangles());
    auto const ray_scene = !scene_.ray_ready()         ? RaySceneStatus::Unavailable
                           : scene_.has_ray_geometry() ? RaySceneStatus::Populated
                                                       : RaySceneStatus::Empty;
    auto       build = scene_.effective_ray_build();
    build.asynchronous &= defer_rays_;
    build.gpu_binary &= scene_.gpu_binary_active();
    return {.ray_scene = ray_scene,
            .has_instances = scene_.has_instances(),
            .has_local_shadow_views = shadows_.has_local_views(),
            .has_local_shadow_lights = scene_.has_local_shadow_lights(),
            .has_shadow_casting_sun = shadows_.has_shadow_casting_sun(),
            // Camera-dependent cascades qualify only after prepare_view.
            // Preflight must include the culling variant a camera move can require.
            .directional_shadow_cached = false,
            .local_shadows_cached = shadows_.local_ready(),
            .has_view_layers = scene_.has_view_layers(),
            .fsr_available = fsr_.active(),
            .perspective_camera = camera.projection_kind == scene::CameraProjection::Perspective,
            .presentation_inputs = fsr_.inputs_ready(),
            .has_nontriangles = scene_.has_nontriangles(),
            .visibility_addressable = !atlas || scene_.visibility_bytes(frame_uses_path_transport(requested)) <= UINT32_MAX,
            .visibility_fits_budget = !atlas || scene_.visibility_fits_budget(frame_uses_path_transport(requested)),
            .has_medium_interfaces = scene_.has_medium_interfaces() || camera.medium_absorption.x > 0.F ||
                                     camera.medium_absorption.y > 0.F || camera.medium_absorption.z > 0.F ||
                                     camera.medium_scattering.x > 0.F || camera.medium_scattering.y > 0.F ||
                                     camera.medium_scattering.z > 0.F,
            .has_complex_path_transport = scene_.has_complex_path_transport(),
            .has_thin_path_transport = scene_.has_thin_path_transport(),
            .ray_geometry_mode = scene_.effective_ray_geometry_mode(),
            .ray_build = build,
            .ray_build_pending = scene_.ray_build_pending(),
            .wave_operations = graphics_.capabilities().wave_operations,
            .shadow_culling_supported = scene_.shadow_culling_capacity() != 0,
            .directional_pages_supported = shadows_.has_shadow_casting_sun(),
            .interactive_materials = interactive_world_ && !lod_ray_queries_,
            .receiver_lists_supported = true,
            .light_slots = scene_.light_count(),
            .local_shadow_mask_supported = scene_.light_count() <= 65U,
            .ray_counters = graphics::graphics_diagnostics_options().ray_counters,
            .procedural_sky = scene_.environment().sky.has_value(),
            .atmosphere_cached = atmosphere_.current(scene_.environment()),
            .has_back_transmission = scene_.has_back_transmission(),
            .has_explicit_optical_interfaces = scene_.has_explicit_optical_interfaces(),
            .has_unsupported_reflection_lobes = scene_.has_unsupported_reflection_lobes(),
            .needs_extended_material = scene_.needs_extended_material()};
}

std::optional<ShadowReceiverResult> Renderer::shadow_receiver(ShadowReceiverRequest request) const {
    auto const frame = latest_completed_frame();
    if (!frame || !frame->shadow_receiver || frame->frame_id != last_recorded_frame_id() || frame->render_width != targets_.width_ ||
        frame->render_height != targets_.height_ || frame->renderer_id != diagnostics_id_ || frame->scene_revision != scene_revision_ ||
        frame->shadow_receiver->request != request || frame->plan.effective.shadow_receiver != request) {
        return std::nullopt;
    }
    return scene_.explain_receiver(shadow_publication(), frame->frame_id, *frame->shadow_receiver);
}

PipelinePreparation Renderer::prepare_pipelines(FramePlan const& plan, bool wait) {
    if (auto const& query = plan.effective.shadow_receiver) {
        if (query->x >= targets_.width_ || query->y >= targets_.height_) {
            return {PipelinePreparation::State::Failed, "Shadow receiver lies outside the internal render grid."};
        }
        if (!scene_.source_light(query->light)) {
            return {PipelinePreparation::State::Failed, "Shadow receiver light slot is absent from the scene."};
        }
        if (!plan.available() || plan.integrates_paths() || plan.effective.software_primary() ||
            plan.effective.technique == Technique::Off || plan.effective.output != Output::Lighting ||
            plan.effective.indirect_debug != IndirectDebug::None || scene_.has_view_layers() || scene_.has_gpu_particles() ||
            !plan.pass(Stage::Lighting).required) {
            return {PipelinePreparation::State::Failed,
                    "Shadow receiver diagnostics require raster lighting with opaque or masked triangles."};
        }
    }
    auto const graphics =
        pipelines_.prepare(plan, scene_.nontriangle_topologies(), scene_.has_refractive_layers(), scene_.has_blended_refractive_layers(),
                           graphics::graphics_diagnostics_options().ray_counters, wait);
    auto const depth = depth_pyramid_.poll_pipelines(*resources_, plan.pass(Stage::DepthPyramid).required, wait);
    auto const exposure = eye_adaptation_.poll_pipelines(*resources_, plan.pass(Stage::EyeAdaptation).required, wait);
    auto const culling = scene_.poll_culling_pipeline(plan, wait, plan.effective.gpu_geometry && mesh_selection_.feedback != nullptr);
    for (auto const preparation : {graphics, depth, culling, exposure})
        if (preparation.state == PipelinePreparation::State::Failed)
            return preparation;
    for (auto const preparation : {graphics, depth, culling, exposure})
        if (preparation.state == PipelinePreparation::State::Pending)
            return preparation;
    return {};
}

PipelinePreparation Renderer::poll_pipelines(Camera const& camera, FrameOptions const& requested) {
    return prepare_pipelines(make_frame_plan(requested, availability(camera, requested)), resources_->pipeline_worker() == nullptr);
}

void Renderer::draw(Camera const& camera, FrameOptions requested, FrameExecution const execution, Bounds const* selection,
                    std::span<OverlayTriangle const> const overlay) {
    if (targets_.preview_ == nullptr) {
        throw std::logic_error("Resize the renderer to a nonempty resolution before rendering.");
    }
    if (execution == FrameExecution::Wait) {
        apply_synchronous_overrides(requested);
    }
    prepare(camera, requested);
    if (resources_->pipeline_worker()) {
        auto const preparation = prepare_pipelines(make_frame_plan(requested, availability(camera, requested)), true);
        if (preparation.state == PipelinePreparation::State::Failed)
            throw std::runtime_error(std::string(preparation.detail));
    }
    // Synchronous callers expect a whole batch. Presenting hosts own their submissions.
    bool const wait = execution != FrameExecution::Queued;
    do {
        static_cast<void>(graphics_.begin());
        try {
            record_frame(camera, requested, selection, overlay, false, execution);
        } catch (...) {
            graphics_.cancel_recording();
            throw;
        }
        graphics_.submit(wait);
        collect_diagnostics();
    } while (execution == FrameExecution::Wait && last_plan_.executes(Stage::Reference) && history_.path_phase() != 0U);
}

void Renderer::record(Camera const& camera, FrameOptions const& requested, Bounds const* selection,
                      std::span<OverlayTriangle const> overlay) {
    record_frame(camera, requested, selection, overlay, interactive_world_, FrameExecution::Queued);
}
void Renderer::record_for_display(Camera const& camera, FrameOptions const& requested, std::function<void()> const& next_submission,
                                  Bounds const* selection, std::span<OverlayTriangle const> overlay) {
    auto const phase = [&] { record_frame(camera, requested, selection, overlay, interactive_world_, FrameExecution::Queued, true); };
    phase();
    while (last_plan_.effective.path_complete_updates && last_plan_.executes(Stage::Reference) && path_phase() != 0U) {
        auto const previous_phase = path_phase();
        next_submission();
        phase();
        if (path_phase() != 0U && path_phase() <= previous_phase)
            throw std::runtime_error("Path sampling restarted during a complete display update.");
    }
}

void Renderer::record_frame(Camera const& camera, FrameOptions const& requested, Bounds const* selection,
                            std::span<OverlayTriangle const> overlay, bool allow_sky_reuse, FrameExecution execution, bool for_display) {
    TAJS_PROFILE_SCOPE_CATEGORY("Renderer.Record", diagnostics::Category::Render);
    auto const begin_ticks = diagnostics::now();
    auto const begin_ns = graphics::diagnostics_nanoseconds();
    auto&      list = graphics_.recording_list();
    if (targets_.preview_ == nullptr) {
        throw std::logic_error("Resize the renderer to a nonempty resolution before recording.");
    }
    // Queue order makes earlier writes usable before fence retirement. A
    // canceled list advanced CPU history without publishing its GPU writes.
    if (interrupted_->exchange(false)) {
        reset_surface_history();
        probes_.invalidate();
        last_plan_ = {};
        camera_culling_ = false;
    }
    lighting_draws_ = {};
    auto recorded = std::make_shared<CompletedRenderFrame>();
    struct FinishRecording {
        explicit FinishRecording(CompletedRenderFrame& value) : frame(value) {}
        FinishRecording(FinishRecording const&) = delete;
        FinishRecording& operator=(FinishRecording const&) = delete;
        CompletedRenderFrame& frame;
        ~FinishRecording() {
            if (frame.record_end_ticks == 0) {
                frame.record_end_ticks = diagnostics::now();
                frame.record_end_ns = graphics::diagnostics_nanoseconds();
            }
        }
    } finish_recording{*recorded};
    recorded->renderer_id = diagnostics_id_;
    recorded->frame_id = diagnostics::next_id();
    recorded->scene_revision = scene_revision_;
    recorded->geometry_updates = pending_geometry_updates_;
    pending_geometry_updates_ = {};
    auto const adapter = graphics_.native().GetAdapterLuid();
    recorded->adapter_luid_low = adapter.LowPart;
    recorded->adapter_luid_high = static_cast<std::uint32_t>(adapter.HighPart);
    recorded->context = diagnostic_context_;
    if (!recorded->context.publication.request_id)
        recorded->context.publication = published_world_;
    recorded->context.camera_revision = camera_identity(camera);
    recorded->camera = camera;
    recorded->record_begin_ticks = begin_ticks;
    recorded->record_begin_ns = begin_ns;
    recorded->cpu_frequency = diagnostics::clock_provider().frequency;
    recorded->cpu_clock_domain = diagnostics::clock_provider().domain;
    recorded->render_width = targets_.width_;
    recorded->render_height = targets_.height_;
    recorded->display_width = targets_.display_width_;
    recorded->display_height = targets_.display_height_;
    graphics::GpuEventScope scene_marker(list, "Renderer.Scene", recorded->frame_id);
    // Admission may only narrow the available providers. Always replay the
    // original view request, retaining all prior denials for this recording.
    auto const initial_availability = availability(camera, requested);
    auto       frame_availability = initial_availability;
    auto       plan = make_frame_plan(requested, frame_availability);
    auto const prepared_guides = plan.guide_mask();
    auto const prepared_split = plan.effective.split_material_resolve;
    auto const constrain = [&](bool& fact, bool value = false) {
        if (fact != value) {
            fact = value;
            plan = make_frame_plan(requested, frame_availability);
        }
    };
    // Resolve diagnostic attachments first. An unavailable diagnostic only
    // presents its preview and must not allocate lights, grids or maps.
    if (includes(plan.pass(Stage::Lighting).writes, FrameProduct::SpecularResponse) &&
        !targets_.prepare_specular_response(includes(plan.pass(Stage::Lighting).writes, FrameProduct::ReflectionSource))) {
        constrain(frame_availability.specular_response_supported);
    }
    if (plan.needs_diffuse_response() && !targets_.prepare_screen_diffuse()) {
        constrain(frame_availability.screen_diffuse_supported);
    }
    if (plan.pass(Stage::Probes).required) {
        auto const& inputs = plan.effective;
        if (!std::isfinite(inputs.probe_strength) || inputs.probe_strength < 0.0F ||
            !ProbeUpdates::valid_grid({camera.position.x, camera.position.y, camera.position.z}, inputs.probe_spacing,
                                      inputs.probe_radius)) {
            constrain(frame_availability.probe_grid_valid);
        } else if (!probes_.admit_atlas()) {
            constrain(frame_availability.probe_atlas_supported);
        }
    }
    if (plan.executes(Stage::ReceiverLights) && !targets_.prepare_receiver_lights()) {
        constrain(frame_availability.receiver_lists_supported);
    }
    bool const mask_denied = plan.executes(Stage::LocalShadowMask) && !targets_.prepare_local_shadow_mask();
    if (mask_denied) {
        constrain(frame_availability.local_shadow_mask_supported);
    }
    if (plan.effective.secondary.active() && !secondary_.prepare(graphics_, plan.effective.secondary)) {
        constrain(frame_availability.secondary_supported);
    }
    if (plan.executes(Stage::MaterialResolve) && !targets_.prepare_evaluated_material())
        constrain(frame_availability.split_material_supported);
    if (!plan.effective.secondary.active()) {
        secondary_.reset();
    }
    // Probe contents survive unrelated views. Compare with the last probe
    // consumer, including its directional environment response on fibers.
    if (plan.uses_probes) {
        auto const&       inputs = plan.effective;
        ProbeInputs const key{inputs.direct_diffuse,
                              inputs.direct_specular,
                              inputs.transmission,
                              inputs.environment_lighting,
                              inputs.environment_lighting && inputs.specular_indirect != scene::SpecularIndirect::Off,
                              inputs.secondary.reduce_normals};
        if (probe_inputs_ && *probe_inputs_ != key)
            probes_.invalidate();
        probe_inputs_ = key;
    }
    // A view can skip probe work for many publications. Only advance after
    // invalidating the cache, before prepare schedules this frame's requests.
    if (plan.uses_probes && probe_cursor_ != world_revision()) {
        auto const dirty = scene_.changes().since(probe_cursor_, scene::ChangeConsumer::Probes);
        if (dirty.full)
            probes_.invalidate();
        else if (dirty.count)
            probes_.invalidate(dirty.bounds(), dirty.shadow_range);
        probe_cursor_ = dirty.through;
    }
    if (plan.uses_probes && !probes_.prepare(camera.position, plan.effective.probe_spacing, plan.effective.probe_radius,
                                             plan.effective.probe_updates_per_frame)) {
        throw std::logic_error("The admitted probe grid has no valid update schedule.");
    }
    if (plan.executes(Stage::DepthPyramid) && !depth_pyramid_.prepare(*targets_.view_depth_.Get(), targets_.width_, targets_.height_)) {
        constrain(frame_availability.depth_pyramid_supported);
    }
    auto const previous_coverage = shadows_.local_coverage();
    shadows_.begin_frame(plan.effective.paged_local_shadows, plan.pass(Stage::LocalShadows).required);
    if (plan.pass(Stage::Shadow).required || plan.pass(Stage::LocalShadows).required) {
        shadows_.prepare_view(camera, static_cast<float>(targets_.width_) / static_cast<float>(targets_.height_), scene_,
                              plan.effective.directional_shadow_pages, plan.effective.shadow_update_budget,
                              plan.executes(Stage::LocalShadows));
        if (plan.effective.directional_shadow_pages && !shadows_.directional_page_stats().admitted) {
            constrain(frame_availability.directional_pages_supported);
        }
        constrain(frame_availability.directional_shadow_cached, shadows_.directional_ready());
    }
    auto const shadow_views =
        shadows_.prepare_updates(plan.executes(Stage::Shadow), plan.executes(Stage::LocalShadows), plan.effective.shadow_update_budget);
    auto const dirty = static_cast<unsigned>(shadow_views.size());
    scene_.admit_detail_commands(plan.effective.gpu_geometry && plan.executes(Stage::Culling) ? plan.effective.geometry_detail_commands
                                                                                              : ~0U);
    auto const indirect = plan.executes(Stage::ShadowCulling) ? scene_.prepare_shadow_culling(dirty) : 0U;
    shadows_.resolve_local_cuts(indirect);
    if (dirty && !indirect && plan.executes(Stage::ShadowCulling)) {
        constrain(frame_availability.shadow_culling_supported);
    }
    plan.capabilities = initial_availability;
    plan.dirty_shadow_views = dirty;
    plan.gpu_shadow_views = indirect;
    plan.shadow_work = shadows_.local_page_stats();
    // Replay can change the selected shader layout after resource admission.
    auto const preparation =
        prepare_pipelines(plan, resources_->pipeline_worker() == nullptr || mask_denied || prepared_guides != plan.guide_mask() ||
                                    prepared_split != plan.effective.split_material_resolve);
    if (preparation.state != PipelinePreparation::State::Ready)
        throw std::runtime_error(std::string(preparation.detail));
    if (plan.effective.directional_shadow_pages) {
        plan.directional_pages = shadows_.directional_page_stats();
    }
    bool const coverage_changed = previous_coverage != shadows_.local_coverage() ||
                                  plan.directional_pages.coverage_revision != last_plan_.directional_pages.coverage_revision;
    plan.lighting_history_invalidated = coverage_changed || (plan.uses_probes && probes_.needs_update());
    if (plan.lighting_history_invalidated) {
        history_.lighting_changed();
        fsr_.invalidate(true);
    }
    auto const& options = plan.effective;
    auto const  width = static_cast<float>(targets_.width_);
    auto const  height = static_cast<float>(targets_.height_);
    auto        projection = camera.projection(static_cast<float>(targets_.display_width_) / static_cast<float>(targets_.display_height_));
    auto const  camera_view = camera.view();
    collect_diagnostics();
    PathPhase phase;
    if (plan.pass(Stage::Reference).required) {
        XMFLOAT4X4 stable_view_projection{};
        XMStoreFloat4x4(&stable_view_projection, camera_view * projection);
        history_.begin_path(stable_view_projection, camera, options, plan.path_uses_surface());
        phase = history_.schedule_path(options, diagnostic_state_->path_timing, execution, scene_.light_count());
        plan.set_reference_cached(phase.samples == 0U, phase.refines_preview());
    }
    bool const temporal = plan.executes(Stage::Reconstruction);
    if (plan.executes(Stage::Upscaling)) {
        projection = fsr_.begin(projection, camera, options);
    } else if (temporal) {
        projection = history_.begin_temporal(camera_view, projection, camera, options);
    } else if (plan.path_uses_surface()) {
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
    if (!options.participating_media) {
        frame.camera_medium_absorption = {};
        frame.camera_medium_scattering = {0, 0, 0, scene_.has_complex_path_transport() ? 2.F : 0.F};
    }
    frame.reflection_distance = options.reflection_range;
    frame.material_descriptor_base = material_texture_srv;
    frame.local_shadow_coverage = shadows_.local_coverage();
    if (plan.uses_probes) {
        plan.indirect = probes_.work(scene_.has_ray_geometry());
    }
    std::optional<ReflectionHistoryKey> reflection_key;
    if (plan.executes(Stage::Reflections) && scene::traces_specular(options.specular_indirect)) {
        auto& work = plan.indirect;
        allocate_reflection_slots(work, options.indirect_ray_budget, scene_.has_ray_geometry() ? targets_.width_ * targets_.height_ : 0U,
                                  reflection_cursor_);
        // The reflection texture is view-local. Retain the previous contents
        // only for stable, unjittered inputs after spatial caches settle.
        if (work.reflection_slots && work.reflection_slots < work.reflection_pixels && !temporal && !plan.executes(Stage::Upscaling) &&
            !options.frame_generation && !work.probe_updates && !plan.shadow_work.deferred_views && !plan.directional_pages.pending) {
            work.accumulates_reflections = true;
            reflection_key = ReflectionHistoryKey{scene_revision_, recorded->context.camera_revision, options.indirect_debug};
            auto const& previous = last_plan_.indirect;
            // The diagnostic fingerprint also contains display controls and inactive
            // requests. Only effective lighting and traversal affect retained hits.
            auto const& prior = last_plan_.effective;
            if (reflection_key == reflection_history_ && same_reflection_inputs(options, prior) && options.ray_build == prior.ray_build &&
                options.ray_geometry_mode == prior.ray_geometry_mode && options.secondary == prior.secondary &&
                work.reflection_pixels == previous.reflection_pixels && work.reflection_slots == previous.reflection_slots) {
                work.reflection_retained =
                    std::min(work.reflection_pixels - work.reflection_slots, previous.reflection_retained + previous.reflection_slots);
                work.oldest_reflection_frames =
                    std::min((work.reflection_pixels - 1U) / work.reflection_slots, previous.oldest_reflection_frames + 1U);
            }
        }
        unsigned const flags = work.reflection_retained ? 1U : 0U;
        frame.indirect_work = {work.reflection_slots, work.reflection_first, work.reflection_pixels, flags};
    }
    frame.composable_controls =
        options.contribution_mask() | (plan.analytic_lighting_enabled() ? 0U : 1U << 16U) |
        (options.uses_screen_diffuse() ? 1U << 17U : 0U) | (options.separate_reflection_source() ? 1U << 18U : 0U) |
        (plan.shadow_work.deferred_views != 0U ? 4U : 0U) | (plan.directional_pages.ready ? 8U : 0U) |
        (plan.executes(Stage::ReceiverLights) ? 32U : 0U) | (options.light_selection == AnalyticLightSelection::WorldAllHits ? 64U : 0U) |
        (options.indirect_debug >= IndirectDebug::DirectDiffuse ? (static_cast<unsigned>(options.indirect_debug) - 4U) << 19U : 0U) |
        (options.indirect_debug == IndirectDebug::ShadowVisibility ? (options.debug_light & 1023U) << 22U : 0U);
    frame.camera_clip_distances = {camera.near_distance_m, camera.far_distance_m,
                                   camera.projection_kind == scene::CameraProjection::Orthographic ? 1.0F : 0.0F,
                                   camera.reflected_y ? 1.0F : 0.0F};
    frame.previous_surface_view_projection = previous_surface_view_;
    frame.surface_controls = {1.0F / width, 1.0F / height, previous_surface_valid_ ? 1.0F : 0.0F, plan.integrates_paths() ? 1.0F : 0.0F};
    set_environment_constants(frame, scene_.environment(), scene_.has_environment());
    // Only plain HDR sources use this spare channel. SH coefficients use RGB.
    frame.environment_irradiance[0].w = float(scene_.environment_peak_count());
    if (!options.participating_media) {
        frame.aerial_controls = {};
        frame.height_fog_controls = {};
    }
    // Bit zero marks a populated ray scene. Bits 1-25 carry the emitter count
    // Bits 26-27 select direct lighting. Bits 28/29 write/read tagged
    // proposals. Bits 30-31 mark spectra and grids.
    auto const write_proposal = options.reproject_light_proposals && plan.path_uses_surface() && scene_.has_ray_geometry() &&
                                !plan.complex_path_transport && !plan.thin_path_transport && !scene_.has_nontriangles() &&
                                scene_.light_count() > 8U && scene_.light_count() <= 128U && scene_.instance_count() <= 127U &&
                                history_.path_samples() == 0U && phase.samples == 1U && phase.count == 1U;
    // A row ID is meaningful only in the same immutable scene publication.
    // Any intervening render, edit, light reorder or surface reset loses it.
    auto const read_proposal =
        write_proposal && previous_surface_valid_ && proposal_scene_revision_ != 0 && proposal_scene_revision_ == scene_revision_;
    recorded->light_proposal_source_frame = read_proposal ? last_recorded_frame_id_ : 0;
    bool const     accumulate = plan.executes(Stage::Reference);
    bool const     path_geometry = accumulate && scene_.has_ray_geometry();
    bool const     grids = path_geometry && options.participating_media && scene_.has_density_fields();
    bool const     spectra = path_geometry && options.spectral_absorption && scene_.has_absorption_spectra();
    unsigned const mesh_lights = grids || spectra || (options.mesh_light_sampling && path_geometry)
                                     ? scene_.prepare_path_data(list, options.mesh_light_sampling, {.grids = grids, .spectra = spectra})
                                     : 0U;
    frame.path_options = {history_.path_samples(), options.reference_bounces | (options.path_seed << 8U),
                          (scene_.has_ray_geometry() ? 1U : 0U) | (mesh_lights << 1U) | (grids ? 0x80000000U : 0U) |
                              (scene_.has_ray_geometry() ? static_cast<unsigned>(options.direct_light_sampling) << 26U : 0U) |
                              (write_proposal ? 0x10000000U : 0U) | (read_proposal ? 0x20000000U : 0U) | (spectra ? 0x40000000U : 0U),
                          phase.samples};
    frame.ambient_controls = {options.ao_radius, options.ao_intensity, static_cast<float>(options.ray_ao_sample_mask), 0.0F};
    frame.previous_view_projection = history_.previous_view();
    plan.previous_surface_available = plan.has_camera_depth() && previous_surface_valid_;
    if (options.depth_prediction != DepthPrediction::Off && options.depth_prediction != DepthPrediction::OrderedPrefix) {
        // Both depth passes and their consumer share the ordered graphics
        // queue. Diagnostics can lag several submissions behind the pyramid.
        if (!plan.previous_surface_available || !last_plan_.executes(Stage::DepthPyramid) ||
            last_camera_.projection_kind != camera.projection_kind || !last_plan_.effective.visibility_buffer()) {
            plan.disable_depth_prediction();
        }
    }
    plan.temporal_history_used = temporal && history_.temporal_valid();
    frame.temporal_controls.x = plan.temporal_history_used ? 1.0F : 0.0F;
    frame.temporal_controls.y = plan.path_uses_surface() ? 1.0F : 0.0F;
    frame.temporal_controls.z = static_cast<float>(phase.stride);
    // The shader consumes a row-major anchor, independent of submission order.
    // Direct tiles already have full-resolution coordinates from the viewport.
    auto const columns = std::min(targets_.width_, phase.stride);
    frame.temporal_controls.w = phase.refines_preview() ? static_cast<float>(phase.y * columns + phase.x) : 0.F;
    if (plan.uses_probes) {
        frame.probe_origin_spacing = probes_.origin_spacing();
        auto const& dimensions = probes_.dimensions();
        frame.probe_dimensions = {dimensions[0U], dimensions[1U], dimensions[2U], 1U};
        frame.probe_controls = {probes_.radius(), options.probe_strength, 0.0F, 0.0F};
    }
    auto const secondary_controls = secondary_.controls(options.secondary, scene_revision_,
                                                        same_secondary_direct(last_plan_.effective, options) ? last_recorded_frame_id_ : 0);
    if (options.secondary.active()) {
        frame.probe_controls.z = static_cast<float>(options.secondary.entries);
        frame.probe_controls.w = static_cast<float>(secondary_controls);
    }
    plan.set_probes_cached(!probes_.needs_update());
    if (plan.executes(Stage::Denoise)) {
        history_.prepare_denoise();
    }

    targets_.prepare_passes(plan);
    if (plan.shared_surfaces) {
        targets_.prepare_primary();
    }
    if (plan.executes(Stage::Composition)) {
        bool const layers = plan.executes(Stage::ViewLayers);
        targets_.prepare_composition(layers, layers && scene_.has_refractive_layers(), layers && scene_.has_blended_refractive_layers());
    }
    auto& visibility_upload = mesh_selection_.status.paging.visibility;
    visibility_upload = {};
    if (plan.executes(Stage::DepthPrepass) && options.visibility_buffer() && !options.depth_only) {
        targets_.prepare_visibility();
        if (!options.identity_only(scene_.has_nontriangles()))
            scene_.prepare_visibility(list, visibility_upload, plan.integrates_paths());
    }
    std::uint64_t surface_upload_bytes = 0;
    surface_instances_address_ = plan.has_camera_depth() ? scene_.surface_instances(graphics_.command_slot(), surface_upload_bytes) : 0;
    auto& slot = frame_slots_[graphics_.command_slot()];
    if (plan.pass(Stage::Atmosphere).required)
        atmosphere_.prepare(graphics_, rtvs_, srvs_);
    prepare_cluster_preview(plan);
    srvs_.begin_frame(graphics_.command_slot(), &list);
    auto const collection = graphics::graphics_diagnostics_options();
    slot.timestamps->enabled(collection.gpu_timestamps);
    std::shared_ptr<GpuDetails> details;
    if (collection.gpu_timestamps && collection.detailed_gpu) {
        if (!slot.detail_timestamps)
            slot.detail_timestamps = std::make_shared<graphics::GpuTimestamps>(graphics_, 2U * GpuDetails::capacity - 1U);
        details = std::make_shared<GpuDetails>(slot.detail_timestamps);
    } else
        slot.detail_timestamps.reset();
    GpuDetailRecording detail_recording(list, details.get());
    recorded->detailed_gpu = bool(details);
    recorded->recording_id = graphics_.recording_snapshot().recording_id;
    plan.geometry_sources = geometry_sources_;
    recorded->path_sample_begin = history_.path_samples();
    recorded->path_samples_generated = phase.completed_samples();
    recorded->temporal_history_frames = temporal ? history_.temporal_frames() + 1U : 0U;
    recorded->path_samples_total = history_.path_samples() + phase.completed_samples();
    recorded->path_phase = phase.index;
    recorded->path_phase_count = phase.count;
    recorded->display_batch = for_display && options.path_complete_updates && phase.count > 1U;
    recorded->path_bounce_budget = phase.bounce_budget;
    recorded->path_controller_slots = phase.controller_slots;
    recorded->path_light_slots = phase.light_slots;
    recorded->path_work_per_ray = phase.work_per_path;
    recorded->path_timing_generation = phase.timing_generation;
    recorded->path_timing_frame = phase.timing_frame;
    recorded->integrator = plan.integrates_paths() ? plan.path_integrator() : "none";
    bool const reflection_pass = plan.executes(Stage::Reflections) && scene::traces_specular(options.specular_indirect);
    auto const counter_stage = plan.ray_counter_stage();
    bool const instrument_rays = collection.ray_counters && counter_stage != Stage::Count && plan.executes(counter_stage);
    bool const count_ao = instrument_rays && counter_stage == Stage::Occlusion;
    plan.effective.path_wavefront = pipelines_.wavefront(plan, instrument_rays);
    recorded->plan = plan;
    recorded->ray_counters.requested = collection.ray_counters;
    recorded->ray_counters.instrumented = instrument_rays;
    recorded->render_settings_identity =
        settings_identity(plan, instrument_rays || options.shadow_receiver.has_value(), recorded->detailed_gpu);
    std::shared_ptr<RayCounters> counters;
    if (instrument_rays) {
        if (!slot.ray_counters)
            slot.ray_counters = std::make_shared<RayCounters>(graphics_);
        counters = slot.ray_counters;
    }
    std::shared_ptr<DiagnosticBuffer> receiver;
    if (options.shadow_receiver) {
        ShadowReceiverSample const seed{.request = *options.shadow_receiver};
        receiver = std::make_shared<DiagnosticBuffer>(graphics_, std::as_bytes(std::span(&seed, 1)));
    }
    // Keep diagnostic copies with their owning submission. No CPU wait and
    // no references to a subsequently republished scene or reused slot.
    using Copies = std::array<std::pair<Stage, SubmissionReadback>, 3>;
    auto copies = collection.submission_counters ? std::make_shared<Copies>() : nullptr;
    auto geometry = copies && (dirty || plan.executes(Stage::DepthPrepass) || plan.executes(Stage::ViewLayers))
                        ? std::make_shared<GeometryQueries>(graphics_, dirty + 2U + unsigned(plan.executes(Stage::ViewLayers)))
                        : nullptr;
    graphics_.observe_recording([recorded, details, geometry, timestamps = slot.timestamps, counters, receiver, copies,
                                 destination = diagnostic_state_, interrupted = interrupted_](auto const& submission) {
        if (!submission.complete() || submission.error != graphics::SubmissionError::None)
            interrupted->store(true);
        if (copies && submission.complete() && submission.error == graphics::SubmissionError::None)
            for (auto const& [stage, copy] : *copies)
                copy.collect(recorded->workload.submissions[static_cast<unsigned>(stage)]);
        if (geometry && submission.complete() && submission.error == graphics::SubmissionError::None)
            geometry->publish(*recorded);
        complete_render_frame(recorded, details, timestamps, counters, receiver, destination, submission);
    });
    record_publication_pending(*recorded);
    graphics::GpuStageEvents                 stage_events(list);
    FramePassCursor                          passes(plan);
    decltype(recorded->workload.submissions) submissions{};
    Stage                                    previous_stage = Stage::Count;
    auto                                     begin_stage = [&](Stage stage) {
        auto const draws = scene_.take_submissions();
        if (previous_stage != Stage::Count)
            submissions[static_cast<unsigned>(previous_stage)] = draws;
        previous_stage = stage;
        bool const execute = passes.next(stage);
        auto const index = static_cast<unsigned>(stage);
        slot.timestamps->stamp(list, index);
        if (details)
            details->stage = execute ? stage : Stage::Count;
        char const* name = nullptr;
        if (execute) {
            name = stages[index].key;
            if (stage == Stage::Reference)
                name = plan.complex_path_transport ? (instrument_rays ? "reference.optical_media.instrumented" : "reference.optical_media")
                       : plan.thin_path_transport  ? (instrument_rays ? "reference.thin_surface.instrumented" : "reference.thin_surface")
                                                   : (instrument_rays ? "reference.opaque_vacuum.instrumented" : "reference.opaque_vacuum");
        }
        stage_events.next(name, recorded->frame_id);
        return execute;
    };
    write_constants(*slot.constants.Get(), std::as_bytes(std::span(&frame, 1U)));
    if (begin_stage(Stage::Atmosphere)) {
        bind_view(list, slot.constants->GetGPUVirtualAddress());
        atmosphere_.record(graphics_, list, rtvs_, srvs_, scene_.environment(), allow_sky_reuse && !plan.integrates_paths(),
                           {pipelines_.transmittance_pipeline_.Get(), pipelines_.multiple_scattering_pipeline_.Get(),
                            pipelines_.sky_radiance_pipeline_.Get(), pipelines_.sky_filter_pipeline_.Get()});
        viewport(list, targets_.width_, targets_.height_);
    }
    auto const request_pages = [&] {
        if (!options.gpu_geometry || !mesh_selection_.feedback || !mesh_window_)
            return;
        auto&      batch = *mesh_selection_.feedback;
        auto const pose = page_pose(camera);
        // begin() can retire a submission after prepare(). Leave that new
        // result intact for the next prepare instead of overwriting it.
        batch.continuous = batch.continuous && tracking_step(last_camera_, camera);
        if (!batch.pending && (batch.unavailable || batch.pose != pose) && !batch.unresolved) {
            XMFLOAT4X4 stable{};
            XMStoreFloat4x4(&stable,
                            camera_view * camera.projection(static_cast<float>(targets_.display_width_) / targets_.display_height_));
            XMFLOAT4 forward{};
            XMStoreFloat4(&forward, XMMatrixTranspose(camera_view).r[2]);
            batch.pose = pose;
            batch.continuous = true;
            batch.unavailable = false;
            batch.ready = false;
            scene_.record_feedback(list, mesh_selection_.feedback, stable, forward, camera.near_distance_m,
                                   camera.projection_kind == scene::CameraProjection::Perspective);
            if (batch.pending) {
                batch.issued_frame = page_frame_;
                batch.unresolved = true;
                ++page_demand_.issued;
            } else {
                batch.pose.reset();
            }
        }
    };
    camera_culling_ = begin_stage(Stage::Culling);
    bool const  predict = options.depth_prediction != DepthPrediction::Off;
    auto* const identity = options.visibility_buffer() ? pipelines_.identity_draws_.Get() : nullptr;
    bool const  history_prediction = predict && options.depth_prediction != DepthPrediction::OrderedPrefix;
    if (camera_culling_) {
        // The current frustum owns eligibility. Project this publication's
        // bounds through the matrix that produced the previous depth.
        scene_.cull(list, frame.view_projection, options, history_prediction ? &depth_pyramid_ : nullptr, identity,
                    history_prediction ? &previous_surface_view_ : nullptr);
        request_pages();
        if (copies)
            (*copies)[0] = {Stage::Culling, scene_.copy_submission_counts(list, false)};
    }

    // An empty range clears the previous draw count without dispatching.
    bool const cull_shadows = begin_stage(Stage::ShadowCulling);
    scene_.cull_shadows(list, shadow_views.first(cull_shadows ? indirect : 0U), options);
    if (copies && cull_shadows)
        (*copies)[1] = {Stage::ShadowCulling, scene_.copy_submission_counts(list, true)};
    bind_view(list, slot.constants->GetGPUVirtualAddress());
    if (begin_stage(Stage::Shadow)) {
        shadows_.record_directional(list, scene_, *pipelines_.shadow_pipeline_.Get(), *pipelines_.local_shadow_pipeline_.Get(),
                                    geometry.get());
    }
    if (begin_stage(Stage::LocalShadows)) {
        shadows_.record_local(list, scene_, *pipelines_.local_shadow_pipeline_.Get(), geometry.get());
        plan.shadow_work = shadows_.local_page_stats();
        recorded->plan.shadow_work = plan.shadow_work;
    }
    if (begin_stage(Stage::DepthPrepass)) {
        GeometryQueryScope query(geometry.get(), list, Stage::DepthPrepass, [] { return "Camera depth"; });
        draw_camera_depth(list, plan);
    }
    if (begin_stage(Stage::DepthPyramid)) {
        depth_pyramid_.record(list, *targets_.view_depth_.Get());
    }
    if (begin_stage(Stage::OcclusionCulling)) {
        // Retest against current depth. History prediction can reject rows
        // anywhere, so its recovery must replay winners in order. A strict
        // prefix already has the right tie order and only needs the suffix.
        scene_.cull(list, frame.view_projection, options, &depth_pyramid_, predict ? identity : nullptr);
        if (!camera_culling_)
            request_pages();
        if (copies)
            (*copies)[2] = {Stage::OcclusionCulling, scene_.copy_submission_counts(list, false)};
        camera_culling_ = true;
        bind_view(list, slot.constants->GetGPUVirtualAddress());
        if (predict) {
            Device::transition(list, *targets_.view_depth_.Get(), sampled_depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
            GeometryQueryScope query(geometry.get(), list, Stage::OcclusionCulling, [] { return "Recovered depth"; });
            // No newly visible rows means the first pass already established
            // exact depth and identity. Predicate both clears and draws.
            bool const predicate = options.depth_prediction == DepthPrediction::Enabled;
            if (predicate)
                scene_.predicate_recovery(list);
            draw_camera_depth(list, plan, true);
            if (predicate)
                list.SetPredication(nullptr, 0, D3D12_PREDICATION_OP_EQUAL_ZERO);
            // The provisional pyramid remains a conservative subset for the
            // next prediction. Only the recovered depth reaches shading.
        }
    }
    auto const record_shader = [&](Stage stage, auto& pipeline) {
        recorded->stage_shaders[static_cast<unsigned>(stage)] = pipelines_.stage_shader(pipeline);
    };
    if (begin_stage(Stage::Surface)) {
        record_shader(Stage::Surface, !plan.effective.visibility_buffer() ? pipelines_.software_primary_pipeline_
                                      : plan.shared_surfaces              ? pipelines_.visibility_resolve_shared_pipeline_
                                                                          : pipelines_.visibility_guides_[plan.guide_mask()]);
        draw_surfaces(list, plan, centered_inverse_projection);
    }
    bool const record_visibility = begin_stage(Stage::Visibility);
    if (receiver) {
        receiver->begin(list);
    }
    if (record_visibility) {
        if (receiver) {
            bind_view(list, slot.constants->GetGPUVirtualAddress(), true);
            list.SetGraphicsRootUnorderedAccessView(ray_diagnostics_root, receiver->address());
        }
        if (options.technique != Technique::Off)
            record_shader(Stage::Visibility, pipelines_.visibility_pipeline(options));
        draw_visibility(list, options);
        if (receiver) {
            bind_view(list, slot.constants->GetGPUVirtualAddress());
        }
    }
    if (begin_stage(Stage::Occlusion)) {
        record_shader(Stage::Occlusion, pipelines_.occlusion_pipeline(options, count_ao));
        if (count_ao) {
            counters->begin(list);
            bind_view(list, slot.constants->GetGPUVirtualAddress(), true);
            list.SetGraphicsRootUnorderedAccessView(ray_diagnostics_root, counters->address());
        }
        draw_occlusion(list, projection, options, count_ao);
        if (count_ao) {
            counters->resolve(list);
            bind_view(list, slot.constants->GetGPUVirtualAddress());
        }
    }
    bool const record_probes = begin_stage(Stage::Probes);
    if (options.secondary.active()) {
        secondary_.begin(graphics_, list, secondary_controls);
    }
    if (record_probes) {
        if (options.secondary.active()) {
            bind_view(list, slot.constants->GetGPUVirtualAddress(), true);
            secondary_.bind(list);
        }
        record_shader(Stage::Probes, options.secondary.active() ? pipelines_.secondary_probes_ : pipelines_.probe_pipeline_);
        probes_.record(list, *(options.secondary.active() ? pipelines_.secondary_probes_ : pipelines_.probe_pipeline_).Get());
        if (options.secondary.active()) {
            bind_view(list, slot.constants->GetGPUVirtualAddress());
        }
        viewport(list, targets_.width_, targets_.height_);
    }
    if (begin_stage(Stage::ReceiverLights)) {
        auto&      table = *targets_.receiver_lights_.Get();
        auto const description = table.GetDesc();
        viewport(list, static_cast<unsigned>(description.Width), description.Height);
        Device::transition(list, table, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        auto const target = rtvs_.cpu(receiver_lights_rtv);
        list.OMSetRenderTargets(1U, &target, FALSE, nullptr);
        record_shader(Stage::ReceiverLights, pipelines_.receiver_lights_pipeline_);
        list.SetPipelineState(pipelines_.receiver_lights_pipeline_.Get());
        {
            auto const detail = gpu_detail(list, "Build receiver lists");
            list.DrawInstanced(3U, 1U, 0U, 0U);
        }
        Device::transition(list, table, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        viewport(list, targets_.width_, targets_.height_);
    }
    if (begin_stage(Stage::LocalShadowMask)) {
        record_shader(Stage::LocalShadowMask, pipelines_.local_mask_pipeline(plan));
        draw_local_shadow_mask(list, plan);
    }
    if (begin_stage(Stage::Sky)) {
        Device::transition(list, *targets_.lighting_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
        auto const target = rtvs_.cpu(1U);
        list.ClearRenderTargetView(target, light_background.data(), 0U, nullptr);
        list.OMSetRenderTargets(1U, &target, FALSE, nullptr);
        record_shader(Stage::Sky, pipelines_.sky_pipeline_);
        draw_sky(list, centered_inverse_projection);
    }
    if (begin_stage(Stage::MaterialResolve)) {
        record_shader(Stage::MaterialResolve, pipelines_.material_resolve_);
        // Only the split resolve exchanges full-precision materials.
        // Reusing the scratch UAV requires ordering both read/write boundaries.
        bind_view(list, slot.constants->GetGPUVirtualAddress(), true);
        auto* const materials = targets_.evaluated_material_.Get();
        list.SetGraphicsRootUnorderedAccessView(ray_diagnostics_root, materials->GetGPUVirtualAddress());
        Device::transition(list, *materials, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
        list.OMSetRenderTargets(0, nullptr, FALSE, nullptr);
        list.SetPipelineState(pipelines_.material_resolve_.Get());
        {
            auto const detail = gpu_detail(list, "Material resolve draw");
            list.DrawInstanced(3, 1, 0, 0);
        }
        tajs::graphics::Device::order_uav(list, materials, D3D12_BARRIER_SYNC_PIXEL_SHADING);
    }
    if (begin_stage(Stage::Lighting)) {
        recorded->stage_shaders[static_cast<unsigned>(Stage::Lighting)] = pipelines_.lighting_shader(plan);
        draw_lighting(list, plan, slot.constants->GetGPUVirtualAddress(), receiver.get());
    }
    if (receiver)
        receiver->resolve(list);
    if (options.split_material_resolve)
        Device::transition(list, *targets_.evaluated_material_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    if (receiver || options.split_material_resolve)
        bind_view(list, slot.constants->GetGPUVirtualAddress());
    if (begin_stage(Stage::Reflections)) {
        bool const count_reflections = instrument_rays && counter_stage == Stage::Reflections;
        if (count_reflections) {
            counters->begin(list);
            bind_view(list, slot.constants->GetGPUVirtualAddress(), true);
            list.SetGraphicsRootUnorderedAccessView(ray_diagnostics_root, counters->address());
        }
        bool const use_table = options.secondary.active() && reflection_pass;
        if (use_table) {
            bind_view(list, slot.constants->GetGPUVirtualAddress(), true);
            secondary_.bind(list, plan.executes(Stage::Probes));
        }
        record_shader(Stage::Reflections,
                      use_table ? pipelines_.secondary_rays_ : pipelines_.reflection_pipeline(options, count_reflections));
        draw_reflections(list, view_projection, plan, count_reflections, use_table);
        if (use_table) {
            bind_view(list, slot.constants->GetGPUVirtualAddress());
        }
        if (count_reflections) {
            counters->resolve(list);
            bind_view(list, slot.constants->GetGPUVirtualAddress());
        }
    }
    if (options.secondary.active()) {
        secondary_.finish(list, scene_revision_, recorded->frame_id);
    }
    if (begin_stage(Stage::Materials)) {
        draw_material_preview(list, options);
    }
    if (begin_stage(Stage::Reference)) {
        auto const* wave = plan.effective.path_wavefront ? &pipelines_.wave_ : nullptr;
        auto&       pipeline = wave ? pipelines_.wave_.generate : pipelines_.path_pipeline(plan, instrument_rays);
        record_shader(Stage::Reference, pipeline);
        if (wave) {
            auto const record_kernel = [&](auto& kernel) { recorded->path_kernels.push_back(pipelines_.stage_shader(kernel)); };
            auto&      kernels = pipelines_.wave_;
            record_kernel(kernels.advance);
            if (!plan.path_uses_surface() || options.reference_bounces > 1U)
                record_kernel(kernels.traverse);
            record_kernel(kernels.shade);
            record_kernel(kernels.shadow);
            if (mesh_lights && options.reference_bounces > 1U)
                record_kernel(kernels.mesh_light);
            if (options.reference_bounces > 1U)
                record_kernel(kernels.continuation);
            record_kernel(kernels.accumulate);
        }
        list.SetComputeRootSignature(pipelines_.path_root_.Get());
        list.SetComputeRootConstantBufferView(0U, slot.constants->GetGPUVirtualAddress());
        list.SetComputeRootDescriptorTable(6U, srvs_.gpu(lights_srv));
        if (counters) {
            counters->begin(list);
            list.SetComputeRootUnorderedAccessView(path_counter_root, counters->address());
        }
        auto const transition_guides = [&](bool entering) {
            if (!plan.path_uses_surface())
                return;
            auto const transition = [&](ID3D12Resource* resource, D3D12_RESOURCE_STATES state) {
                constexpr auto read = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
                if (resource)
                    Device::transition(list, *resource, entering ? state : read, entering ? read : state);
            };
            for (auto* resource : {targets_.primary_material_.Get(), targets_.primary_uv_.Get(), targets_.primary_coat_.Get(),
                                   targets_.primary_vertex_modulation_.Get(), targets_.normals_.Get(), targets_.geometric_normals_.Get(),
                                   targets_.motion_.Get()})
                transition(resource, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
            transition(targets_.view_depth_.Get(), sampled_depth);
        };
        list.OMSetRenderTargets(0U, nullptr, FALSE, nullptr);
        transition_guides(true);
        if (wave && details) {
            if (!slot.path_readback)
                slot.path_readback = graphics::create_buffer(graphics_.native(), path_counter_bytes, D3D12_HEAP_TYPE_READBACK,
                                                             D3D12_RESOURCE_STATE_COPY_DEST, L"Path bounce readback",
                                                             graphics::MemorySubsystem::Diagnostics);
            details->path_readback = slot.path_readback;
        }
        history_.record_path(list, centered_inverse_projection, *pipeline.Get(), phase, wave, mesh_lights != 0U,
                             *pipelines_.path_dispatch_.Get(), details ? details->path_readback.Get() : nullptr);
        transition_guides(false);
        if (counters)
            counters->resolve(list);
    }
    if (begin_stage(Stage::PathResolve)) {
        history_.resolve_path_phase(list, *pipelines_.path_phase_pipeline_.Get());
    }
    // Never present a partially written tile batch over the last complete image.
    bool const publish_batch = phase.completed_samples() != 0U;
    if (begin_stage(Stage::Denoise)) {
        history_.record_denoise(list, *pipelines_.path_denoise_pipeline_.Get(), publish_batch);
    }
    if (begin_stage(Stage::Composition)) {
        compose_radiance(list, plan);
    }
    if (begin_stage(Stage::ViewLayers)) {
        GeometryQueryScope query(geometry.get(), list, Stage::ViewLayers, [] { return "Ordered layers"; });
        draw_view_layers(list, options, camera_view, view_projection);
    }
    if (begin_stage(Stage::Reconstruction)) {
        record_shader(Stage::Reconstruction, pipelines_.temporal_pipeline_);
        history_.record_temporal(list, *pipelines_.temporal_pipeline_.Get());
    }
    bool const record_upscaling = begin_stage(Stage::Upscaling);
    auto const record_fsr = [&] {
        // A single recording prepares both upscaling and generation guides.
        fsr_.record(list, slot.constants->GetGPUVirtualAddress(), *targets_.composited_radiance_.Get(), *targets_.view_depth_.Get(),
                    *targets_.motion_.Get(), camera, options, recorded->frame_id);
        bind_view(list, slot.constants->GetGPUVirtualAddress());
    };
    if (record_upscaling)
        record_fsr();
    if (begin_stage(Stage::PresentationInputs))
        record_fsr();
    bool const record_eye_adaptation = begin_stage(Stage::EyeAdaptation);
    auto const source = [&]() -> ViewHistory::Image {
        if (!plan.available())
            return {};
        switch (plan.output_product) {
            case FrameProduct::PrimitiveVisibility:
                // The preview reads the uint2 identity directly at t135.
                return {static_cast<unsigned>(Output::Depth), nullptr};
            case FrameProduct::UpscaledRadiance:
                return {fsr_output_srv, fsr_.output()};
            case FrameProduct::DenoisedRadiance:
                return history_.denoised_image();
            case FrameProduct::ReferenceRadiance:
            case FrameProduct::ReconstructedLighting:
                return history_.preview_image(plan.output_product == FrameProduct::ReferenceRadiance, publish_batch);
            case FrameProduct::CompositedRadiance:
                return {composited_radiance_srv, targets_.composited_radiance_.Get()};
            default:
                return {static_cast<unsigned>(options.output), options.output == Output::Lighting ? targets_.lighting_.Get() : nullptr};
        }
    }();
    if (record_eye_adaptation) {
        eye_adaptation_.record(list, *source.resource, source.srv, options);
    } else {
        eye_adaptation_.reset();
    }
    if (!begin_stage(Stage::Preview))
        throw std::logic_error("The display pass must execute even for an unavailable output.");
    viewport(list, targets_.display_width_, targets_.display_height_);
    XMFLOAT4X4 stable_view_projection{};
    XMStoreFloat4x4(&stable_view_projection, camera_view * camera.projection(static_cast<float>(targets_.display_width_) /
                                                                             static_cast<float>(targets_.display_height_)));
    PreviewInputs const preview{.view_projection = stable_view_projection,
                                .near_distance_m = camera.near_distance_m,
                                .far_distance_m = camera.far_distance_m,
                                .orthographic = frame.camera_clip_distances.z,
                                .source = source.srv};
    FrameConstants      display{};
    display.view_projection = preview.view_projection;
    display.camera_clip_distances = frame.camera_clip_distances;
    display.camera_position = frame.camera_position;
    display.surface_inverse_view_projection = frame.surface_inverse_view_projection;
    write_constants(*slot.preview_constants.Get(), std::as_bytes(std::span(&display, 1U)));
    list.SetGraphicsRootConstantBufferView(0U, slot.preview_constants->GetGPUVirtualAddress());
    draw_preview(list, plan, preview, selection, overlay);
    if (plan.effective.frame_generation) {
        draw_preview(list, plan, preview, nullptr, {}, PreviewLayer::Scene);
        draw_preview(list, plan, preview, selection, overlay, PreviewLayer::Overlay);
    }
    begin_stage(Stage::Count);
    if (plan.has_camera_depth()) {
        Device::transition(list, *targets_.view_depth_.Get(), sampled_depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
    }
    slot.timestamps->resolve(list);
    if (geometry)
        geometry->resolve(list);
    if (details)
        details->resolve(list);
    shadows_.finish_frame(plan.executes(Stage::Shadow), plan.executes(Stage::LocalShadows));
    if (plan.has_camera_depth()) {
        finish_surface_frame(frame.view_projection);
    }
    if (plan.executes(Stage::Probes)) {
        probes_.finish_update();
    }
    history_.finish_frame(frame.view_projection, options, phase, temporal);
    proposal_scene_revision_ = write_proposal ? scene_revision_ : 0;
    reflection_history_ = reflection_key;
    reflection_cursor_ = next_reflection_slot(plan.indirect);
    last_camera_ = camera;
    last_inverse_view_projection_ = frame.surface_inverse_view_projection;
    last_preview_inputs_ = preview;
    last_plan_ = plan;
    recorded->workload = {.instances = scene_.instance_count(),
                          .lights = scene_.light_count(),
                          .surface_upload_bytes = surface_upload_bytes,
                          .uploads = scene_upload_stats_,
                          .detail_pages = mesh_selection_.status.paging,
                          .material_mips = scene_.material_mips(),
                          .particles = scene_.particle_publication(),
                          .lighting_triangle_draws = lighting_draws_.geometry.triangles,
                          .lighting_line_draws = lighting_draws_.geometry.lines,
                          .lighting_point_draws = lighting_draws_.geometry.points,
                          .lighting_indirect_draws = lighting_draws_.geometry.indirect,
                          .lighting_fullscreen_draws = lighting_draws_.fullscreen_resolves,
                          .pixel_samples = phase.pixel_samples(),
                          .submission_counters = bool(copies),
                          .submissions = submissions};
    ++page_frame_;
    mesh_selection_.status.paging.feedback_refresh = false;
    mesh_selection_.status.paging.feedback_age_frames = 0;
    recorded->record_end_ticks = diagnostics::now();
    recorded->record_end_ns = graphics::diagnostics_nanoseconds();
    mesh_transfers_pending_ = false;
    recorded_scene_revision_ = scene_revision_;
    last_recorded_frame_id_ = recorded->frame_id;
    last_recorded_context_ = recorded->context;
}

void Renderer::prepare_cluster_preview(FramePlan const& plan) {
    // Reuse immutable ranges across views of the same publication.
    // Recycle each reference only when its recording slot is fence-safe.
    auto& current = frame_slots_[graphics_.command_slot()].cluster_preview;
    if (!plan.available() || !cluster_output(plan.effective.output)) {
        current.reset();
        return;
    }
    if (!current || current->revision != scene_revision_) {
        auto const cached = std::ranges::find_if(
            frame_slots_, [&](auto const& slot) { return slot.cluster_preview && slot.cluster_preview->revision == scene_revision_; });
        if (cached != frame_slots_.end())
            current = cached->cluster_preview;
        else {
            auto       next = std::make_shared<ClusterPreview>(scene_revision_, scene_.source_instances());
            auto const bytes = std::as_bytes(std::span(next->table));
            next->buffer =
                graphics::create_buffer(graphics_.native(), bytes.size(), D3D12_HEAP_TYPE_UPLOAD, D3D12_RESOURCE_STATE_GENERIC_READ,
                                        L"Cluster preview", graphics::MemorySubsystem::FrameTargets);
            write_constants(*next->buffer.Get(), bytes);
            current = std::move(next);
        }
    }
    structured_view(graphics_.native(), current->buffer.Get(), static_cast<unsigned>(current->table.size()), sizeof(ClusterPreview::Entry),
                    srvs_.cpu(cluster_preview_srv));
}

void Renderer::record_preview_overlay(Bounds const* selection, std::span<OverlayTriangle const> const overlay) {
    TAJS_PROFILE_SCOPE_CATEGORY("Renderer.PreviewOverlay", diagnostics::Category::Render);
    if (recorded_scene_revision_ != scene_revision_ || interrupted_->load() || !last_plan_.executes(Stage::Preview)) {
        return;
    }
    auto&                   list = graphics_.recording_list();
    graphics::GpuEventScope marker(list, "Renderer.PreviewOverlay", last_recorded_frame_id_);
    auto const              slot = graphics_.command_slot();
    prepare_cluster_preview(last_plan_);
    srvs_.begin_frame(slot, &list);
    auto&          constants = *frame_slots_[slot].preview_constants.Get();
    FrameConstants display{};
    display.view_projection = last_preview_inputs_.view_projection;
    display.camera_position = {last_camera_.position.x, last_camera_.position.y, last_camera_.position.z, 1.F};
    display.surface_inverse_view_projection = last_inverse_view_projection_;
    display.camera_clip_distances = {last_preview_inputs_.near_distance_m, last_preview_inputs_.far_distance_m,
                                     last_preview_inputs_.orthographic, 0.0F};
    write_constants(constants, std::as_bytes(std::span(&display, 1U)));

    bind_view(list, constants.GetGPUVirtualAddress());
    viewport(list, targets_.display_width_, targets_.display_height_);
    bool const depth = last_plan_.available() &&
                       (output_source(last_plan_.effective.output) == Output::Depth || visibility_output(last_plan_.effective.output));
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

void Renderer::bind_view(ID3D12GraphicsCommandList& list, D3D12_GPU_VIRTUAL_ADDRESS const constants, bool ray_diagnostics) const {
    std::array const heaps{srvs_.native(), material_samplers_.native()};
    list.SetDescriptorHeaps(graphics::d3d_uint<heaps.size()>(), heaps.data());
    list.SetGraphicsRootSignature(ray_diagnostics ? pipelines_.ray_diagnostic_root_.Get() : pipelines_.root_.Get());
    list.SetGraphicsRootConstantBufferView(0U, constants);
    // A list can record multiple views that have identical root signatures but different heaps.
    for (auto const slot : {1U, 3U, 4U, 5U}) {
        list.SetGraphicsRootDescriptorTable(slot, srvs_.gpu(material_texture_srv));
    }
    list.SetGraphicsRootDescriptorTable(6U, srvs_.gpu(lights_srv));
    list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

PreviewTexture Renderer::preview_texture() const {
    if (interrupted_->load() || !last_plan_.executes(Stage::Preview)) {
        return {};
    }
    return {.resource = targets_.preview_.Get(), .width = targets_.display_width_, .height = targets_.display_height_};
}

PreviewTexture Renderer::hudless_texture() const {
    if (interrupted_->load() || !last_plan_.effective.frame_generation || !targets_.hudless_preview_)
        return {};
    return {.resource = targets_.hudless_preview_.Get(), .width = targets_.display_width_, .height = targets_.display_height_};
}

PreviewTexture Renderer::overlay_texture() const {
    if (interrupted_->load() || !last_plan_.effective.frame_generation || !targets_.overlay_preview_)
        return {};
    return {.resource = targets_.overlay_preview_.Get(), .width = targets_.display_width_, .height = targets_.display_height_};
}

std::optional<graphics::FrameGenerationInput> Renderer::frame_generation_inputs() const {
    if (interrupted_->load() || !last_plan_.effective.frame_generation || !fsr_.inputs_ready())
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
    input.scene_image_id = last_recorded_frame_id_;
    input.renderer_id = diagnostics_id_;
    input.view_id = last_recorded_context_.view_id;
    input.host_id = last_recorded_context_.host_id;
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
    eye_adaptation_.reset();
    scene_.reset_surface_history();
    previous_surface_valid_ = false;
    proposal_scene_revision_ = 0;
    secondary_.reset();
    reflection_history_.reset();
    reflection_cursor_ = 0;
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

void Renderer::draw_camera_depth(ID3D12GraphicsCommandList& list, FramePlan const& plan, bool recovery) {
    bool const ordered = plan.effective.depth_prediction == DepthPrediction::OrderedPrefix;
    bool const preserve = ordered && recovery;
    viewport(list, targets_.width_, targets_.height_);
    auto const depth = dsvs_.cpu(1U);
    auto const visibility = rtvs_.cpu(visibility_buffer_rtv);
    bool const identity = plan.effective.visibility_buffer() && !plan.effective.depth_only;
    if (identity) {
        Device::transition(list, *targets_.visibility_buffer_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                           D3D12_RESOURCE_STATE_RENDER_TARGET);
        if (!preserve)
            list.ClearRenderTargetView(visibility, empty_background.data(), 0U, nullptr);
    }
    list.OMSetRenderTargets(identity ? 1U : 0U, identity ? &visibility : nullptr, FALSE, &depth);
    if (!preserve)
        list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1.0F, 0U, 0U, nullptr);
    list.SetGraphicsRootShaderResourceView(surface_instances_root, surface_instances_address_);
    list.SetPipelineState(identity ? pipelines_.visibility_identity_pipeline_.Get() : pipelines_.visibility_depth_pipeline_.Get());
    // Point and line coverage is added to the resolved products afterward.
    list.SetGraphicsRoot32BitConstant(primitive_base_root, 0U, 0U);
    {
        auto const detail = gpu_detail(list, identity ? "Depth and triangle ID geometry" : "Depth geometry");
        if (ordered)
            scene_.draw_ordered_depth(list, recovery);
        else
            scene_.draw(list, camera_culling_, plan.integrates_paths());
    }
    if (identity) {
        Device::transition(list, *targets_.visibility_buffer_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    }
    Device::transition(list, *targets_.view_depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, sampled_depth);
}

// Shared by the primary hit writer and the material preview reader.
static unsigned material_channel(Output output) {
    if (output == Output::TriangleIdentity)
        return 11U;
    if (output >= Output::LinearDepth && output <= Output::MaterialId)
        return 7U + static_cast<unsigned>(output) - static_cast<unsigned>(Output::LinearDepth);
    if (attribute_output(output))
        return 4U + static_cast<unsigned>(output) - static_cast<unsigned>(Output::Uv0);
    return static_cast<unsigned>(output) - static_cast<unsigned>(Output::BaseColor);
}

void Renderer::draw_surfaces(ID3D12GraphicsCommandList& list, FramePlan const& plan, XMMATRIX const& centered_inverse_projection) {
    constexpr auto                        sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto                        writable = D3D12_RESOURCE_STATE_RENDER_TARGET;
    std::array<ID3D12Resource*, 8U> const all_products{targets_.normals_.Get(),          targets_.geometric_normals_.Get(),
                                                       targets_.motion_.Get(),           targets_.surface_id_.Get(),
                                                       targets_.primary_material_.Get(), targets_.primary_uv_.Get(),
                                                       targets_.primary_coat_.Get(),     targets_.primary_vertex_modulation_.Get()};
    bool const                            prepassed = plan.executes(Stage::DepthPrepass);
    viewport(list, targets_.width_, targets_.height_);
    std::array const                           all_targets{rtvs_.cpu(4U),
                                                           rtvs_.cpu(7U),
                                                           rtvs_.cpu(motion_rtv),
                                                           rtvs_.cpu(surface_id_rtv),
                                                           rtvs_.cpu(primary_material_rtv),
                                                           rtvs_.cpu(primary_uv_rtv),
                                                           rtvs_.cpu(primary_coat_rtv),
                                                           rtvs_.cpu(primary_vertex_modulation_rtv)};
    unsigned const                             attachments = plan.shared_surfaces ? 0xffU : plan.guide_mask();
    std::array<ID3D12Resource*, 8>             active{};
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 8> packed{};
    unsigned                                   product_count = 0;
    for (unsigned i = 0; i < all_products.size(); ++i) {
        if (attachments & (1U << i)) {
            active[product_count] = all_products[i];
            packed[product_count++] = all_targets[i];
        }
    }
    auto const products = std::span(active).first(product_count);
    graphics::transition_textures(list, products, sampled, writable);
    auto const targets = std::span(packed).first(product_count);
    auto const depth = dsvs_.cpu(prepassed ? 2U : 1U);
    list.OMSetRenderTargets(product_count, targets.data(), FALSE, plan.effective.visibility_buffer() ? nullptr : &depth);
    for (auto const target : targets) {
        list.ClearRenderTargetView(target, empty_background.data(), 0U, nullptr);
    }
    if (!prepassed) {
        list.ClearDepthStencilView(depth, D3D12_CLEAR_FLAG_DEPTH, 1.0F, 0U, 0U, nullptr);
    }
    list.SetGraphicsRootShaderResourceView(surface_instances_root, surface_instances_address_);
    if (plan.effective.visibility_buffer()) {
        list.SetPipelineState(plan.shared_surfaces ? pipelines_.visibility_resolve_shared_pipeline_.Get()
                                                   : pipelines_.visibility_guides_[plan.guide_mask()].Get());
        {
            auto const detail = gpu_detail(list, "Fullscreen surface draw");
            list.DrawInstanced(3U, 1U, 0U, 0U);
        }
    } else {
        XMFLOAT4X4 inverse{};
        XMStoreFloat4x4(&inverse, centered_inverse_projection);
        list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, &inverse, 0U);
        list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(ray_nodes_srv));
        list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
        auto const output = plan.effective.output;
        list.SetGraphicsRoot32BitConstant(
            primitive_base_root,
            output == Output::TriangleIdentity || std::ranges::contains(attribute_outputs, output) ? material_channel(output) : 0U, 0U);
        list.SetPipelineState(pipelines_.software_primary_pipeline_.Get());
        {
            auto const detail = gpu_detail(list, "Fullscreen surface draw");
            list.DrawInstanced(3U, 1U, 0U, 0U);
        }
    }
    if (scene_.has_nontriangles()) {
        // Exact D3D point/line raster coverage shares depth, material IDs, motion,
        // selection and normals with the triangle primary provider. It never
        // interprets a point/line primitive ID as a triangle atlas offset.
        bool const read_depth = plan.effective.visibility_buffer();
        if (read_depth)
            Device::transition(list, *targets_.view_depth_.Get(), sampled_depth, D3D12_RESOURCE_STATE_DEPTH_WRITE);
        auto const writable_depth = dsvs_.cpu(1U);
        list.OMSetRenderTargets(product_count, targets.data(), FALSE, &writable_depth);
        auto const& pipeline = plan.shared_surfaces ? pipelines_.shared_surface_pipeline_ : pipelines_.surface_pipeline_;
        {
            auto const detail = gpu_detail(list, "Point and line surfaces");
            scene_.draw(list, camera_culling_, pipelines_.tail(pipeline), plan.integrates_paths(), true);
        }
        if (read_depth)
            Device::transition(list, *targets_.view_depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, sampled_depth);
    }
    graphics::transition_textures(list, products, writable, sampled);
    if (!prepassed) {
        Device::transition(list, *targets_.view_depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE, sampled_depth);
    }
}

void Renderer::draw_visibility(ID3D12GraphicsCommandList& list, FrameOptions const& options) const {
    auto const technique = options.technique;
    Device::transition(list, *targets_.visibility_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    viewport(list, targets_.width_, targets_.height_);
    auto const target = rtvs_.cpu(0U);
    auto const depth = dsvs_.cpu(2U);
    list.ClearRenderTargetView(target, occlusion_background.data(), 0U, nullptr);
    if (technique == Technique::Off) {
        Device::transition(list, *targets_.visibility_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET,
                           D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
        return;
    }
    bool const ray_traced = traces_shadows(technique);
    bool const primary = uses_primary_visibility_pass(options);
    bool const resolve = resolves_map_visibility(options);
    list.OMSetRenderTargets(1U, &target, FALSE, nullptr);
    auto* const pipeline = pipelines_.visibility_pipeline(options).Get();
    list.SetPipelineState(pipeline);
    if (resolve) {
        list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(static_cast<unsigned>(Output::ShadowMap)));
        list.SetGraphicsRootShaderResourceView(surface_instances_root, surface_instances_address_);
        std::array<std::uint32_t, pass_constant_count> const parameters{shadow_filter_mode(technique),
                                                                        std::bit_cast<std::uint32_t>(options.shadow_filter_scale)};
        list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, parameters.data(), 0U);
        {
            auto const detail = gpu_detail(list, "Triangle receiver resolve");
            list.DrawInstanced(3U, 1U, 0U, 0U);
        }
        if (scene_.has_nontriangles()) {
            list.OMSetRenderTargets(1U, &target, FALSE, &depth);
            list.SetGraphicsRoot32BitConstant(2U, std::bit_cast<std::uint32_t>(options.shadow_filter_scale), 0U);
            auto const& tail = pipelines_.tail_visibility_[static_cast<unsigned>(technique)];
            {
                auto const detail = gpu_detail(list, "Point and line receivers");
                scene_.draw(list, camera_culling_, pipelines_.tail(tail), false, true);
            }
        }
    } else if (primary) {
        std::array<std::uint32_t, pass_constant_count> const parameters{ray_traced ? 1U : 0U, shadow_filter_mode(technique),
                                                                        std::bit_cast<std::uint32_t>(options.shadow_filter_scale)};
        list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, parameters.data(), 0U);
        list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(static_cast<unsigned>(Output::ShadowMap)));
        list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(ray_nodes_srv));
        list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
        {
            auto const detail = gpu_detail(list, "Fullscreen shadow draw");
            list.DrawInstanced(3U, 1U, 0U, 0U);
        }
    } else if (ray_traced) {
        list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(static_cast<unsigned>(Output::Depth)));
        list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(ray_nodes_srv));
        list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
        {
            auto const detail = gpu_detail(list, "Fullscreen shadow draw");
            list.DrawInstanced(3U, 1U, 0U, 0U);
        }
    }
    Device::transition(list, *targets_.visibility_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_occlusion(ID3D12GraphicsCommandList& list, XMMATRIX const& projection, FrameOptions const& options,
                              bool counters) const {
    Device::transition(list, *targets_.occlusion_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto const target = rtvs_.cpu(3U);
    list.OMSetRenderTargets(1U, &target, FALSE, nullptr);
    list.ClearRenderTargetView(target, occlusion_background.data(), 0U, nullptr);
    list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(static_cast<unsigned>(Output::Depth)));
    if (options.ray_ambient_occlusion) {
        list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(ray_nodes_srv));
        list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
    } else {
        list.SetGraphicsRootDescriptorTable(3U, srvs_.gpu(static_cast<unsigned>(Output::Normals)));
        XMFLOAT4X4 matrix{};
        XMStoreFloat4x4(&matrix, projection);
        std::array<float, pass_constant_count> const parameters{matrix._11, matrix._22,        matrix._33,
                                                                matrix._43, options.ao_radius, options.ao_intensity};
        list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, parameters.data(), 0U);
    }
    list.SetPipelineState(pipelines_.occlusion_pipeline(options, counters).Get());
    {
        auto const detail = gpu_detail(list, "Occlusion draw");
        list.DrawInstanced(3U, 1U, 0U, 0U);
    }
    Device::transition(list, *targets_.occlusion_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_local_shadow_mask(ID3D12GraphicsCommandList& list, FramePlan const& plan) {
    auto const& frame = plan.effective;
    auto&       mask = *targets_.local_shadow_mask_.Get();
    auto const  target = rtvs_.cpu(local_shadow_mask_rtv);
    Device::transition(list, mask, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    list.OMSetRenderTargets(1U, &target, FALSE, nullptr);
    list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(ray_nodes_srv));
    list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
    std::array<std::uint32_t, pass_constant_count> const options{frame.transmission && scene_.has_back_transmission() ? 1U : 0U};
    list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, options.data(), 0U);
    list.SetPipelineState(pipelines_.local_mask_pipeline(plan).Get());
    {
        auto const detail = gpu_detail(list, "Fullscreen local mask");
        list.DrawInstanced(3U, 1U, 0U, 0U);
    }
    Device::transition(list, mask, D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_lighting(ID3D12GraphicsCommandList& list, FramePlan const& plan, D3D12_GPU_VIRTUAL_ADDRESS constants,
                             DiagnosticBuffer const* receiver) {
    auto const&    frame = plan.effective;
    bool const     show_probes = frame.output == Output::ProbeDiffuse;
    bool const     diffuse = diffuse_inputs(frame);
    auto const     outputs = receiver_outputs(frame);
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr auto writable = D3D12_RESOURCE_STATE_RENDER_TARGET;
    auto&          color = show_probes ? *targets_.material_preview_.Get() : *targets_.lighting_.Get();
    auto const     target = rtvs_.cpu(show_probes ? 6U : 1U);
    auto const     depth = dsvs_.cpu(2U);
    // A visible sky leaves the camera target writable. Otherwise the lighting
    // pass owns initialization, including every uncovered background pixel.
    if (show_probes || !frame.visible_background) {
        Device::transition(list, color, sampled, writable);
        list.ClearRenderTargetView(target, show_probes ? empty_background.data() : light_background.data(), 0U, nullptr);
    }
    // Material diagnostics and SSIL are mutually exclusive. Reuse that HDR
    // allocation for the current frame's direct diffuse and emitted radiance.
    auto const                                 count = lighting_target_count(outputs);
    std::array<D3D12_CPU_DESCRIPTOR_HANDLE, 5> colors{target};
    if (diffuse) {
        Device::transition(list, *targets_.material_preview_.Get(), sampled, writable);
        Device::transition(list, *targets_.screen_diffuse_response_.Get(), sampled, writable);
        colors[1] = rtvs_.cpu(6U);
        colors[2] = rtvs_.cpu(screen_diffuse_response_rtv);
        list.ClearRenderTargetView(colors[1], empty_background.data(), 0U, nullptr);
        list.ClearRenderTargetView(colors[2], empty_background.data(), 0U, nullptr);
    }
    if (frame.needs_specular_response()) {
        Device::transition(list, *targets_.specular_response_.Get(), sampled, writable);
        auto const slot = specular_slot(outputs);
        colors[slot] = rtvs_.cpu(specular_response_rtv);
        list.ClearRenderTargetView(colors[slot], empty_background.data(), 0U, nullptr);
        if (frame.separate_reflection_source()) {
            Device::transition(list, *targets_.reflection_source_.Get(), sampled, writable);
            colors[slot + 1U] = rtvs_.cpu(reflection_source_rtv);
            list.ClearRenderTargetView(colors[slot + 1U], empty_background.data(), 0U, nullptr);
        }
    }
    if (receiver) {
        // Sky uses the regular root. Switch only for the selected lighting pass.
        bind_view(list, constants, true);
        list.SetGraphicsRootUnorderedAccessView(ray_diagnostics_root, receiver->address());
    }
    list.OMSetRenderTargets(count, colors.data(), FALSE, nullptr);
    list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(static_cast<unsigned>(Output::Visibility)));
    list.SetGraphicsRootDescriptorTable(3U, srvs_.gpu(static_cast<unsigned>(Output::Occlusion)));
    list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(ray_nodes_srv));
    list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
    std::array<std::uint32_t, pass_constant_count> const options{
        frame.ambient_occlusion ? 1U : 0U, plan.trace_local_shadows ? 1U : 0U, frame.technique == Technique::Hard ? 0U : 1U,
        maps_shadows(frame.technique) && shadows_.has_local_views() ? 1U : 0U, frame.output == Output::ProbeDiffuse ? 1U : 0U};
    list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, options.data(), 0U);
    if (frame.software_primary()) {
        list.SetPipelineState(pipelines_.primary_lighting_pipeline(plan, outputs).Get());
        {
            auto const detail = gpu_detail(list, "Software surface lighting");
            list.DrawInstanced(3U, 1U, 0U, 0U);
        }
        ++lighting_draws_.fullscreen_resolves;
    } else {
        list.SetPipelineState(pipelines_.lighting_pipeline(plan, outputs).Get());
        {
            auto const detail = gpu_detail(list, "Triangle lighting resolve");
            list.DrawInstanced(3U, 1U, 0U, 0U);
        }
        ++lighting_draws_.fullscreen_resolves;
        if (scene_.has_nontriangles()) {
            // Point and line products already own their nearest camera depth.
            // Their exact native raster coverage overwrites the triangle resolve
            // only where that primitive won, without replaying triangle draws.
            list.OMSetRenderTargets(count, colors.data(), FALSE, &depth);
            {
                auto const  detail = gpu_detail(list, "Point and line lighting");
                auto const& tail = pipelines_.tail_lighting_.select(plan.inline_local_shadows())[outputs];
                scene_.draw(list, camera_culling_, pipelines_.tail(tail), false, true, &lighting_draws_.geometry);
            }
        }
    }
    Device::transition(list, color, writable, sampled);
    if (diffuse) {
        Device::transition(list, *targets_.material_preview_.Get(), writable, sampled);
        Device::transition(list, *targets_.screen_diffuse_response_.Get(), writable, sampled);
    }
    if (frame.needs_specular_response()) {
        Device::transition(list, *targets_.specular_response_.Get(), writable, sampled);
        if (frame.separate_reflection_source()) {
            Device::transition(list, *targets_.reflection_source_.Get(), writable, sampled);
        }
    }
}

void Renderer::draw_sky(ID3D12GraphicsCommandList& list, XMMATRIX const& centered_inverse_projection) const {
    XMFLOAT4X4 matrix{};
    XMStoreFloat4x4(&matrix, centered_inverse_projection);
    list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, &matrix, 0U);
    list.SetPipelineState(pipelines_.sky_pipeline_.Get());
    {
        auto const detail = gpu_detail(list, "Sky draw");
        list.DrawInstanced(3U, 1U, 0U, 0U);
    }
}

void Renderer::draw_reflections(ID3D12GraphicsCommandList& list, XMMATRIX const& view_projection, FramePlan const& plan, bool instrument,
                                bool secondary) const {
    auto const provider = plan.specular.effective;
    bool const preserve = plan.indirect.reflection_retained != 0U;
    bool const separate_source = plan.effective.separate_reflection_source();
    Device::transition(list, *targets_.reflections_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto const target = rtvs_.cpu(5U);
    list.OMSetRenderTargets(1U, &target, FALSE, nullptr);
    if (!preserve) {
        list.ClearRenderTargetView(target, empty_background.data(), 0U, nullptr);
    }
    list.SetGraphicsRootDescriptorTable(1U, srvs_.gpu(separate_source ? reflection_source_srv : static_cast<unsigned>(Output::Lighting)));
    list.SetGraphicsRootDescriptorTable(3U, srvs_.gpu(history_.previous_temporal_surface_srv()));
    if (provider != FrameProvider::ScreenSpaceReflections) {
        list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(ray_nodes_srv));
        list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(ray_triangles_srv));
    }
    XMFLOAT4X4 inverse_view_projection{};
    XMStoreFloat4x4(&inverse_view_projection, XMMatrixInverse(nullptr, view_projection));
    list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, &inverse_view_projection, 0U);
    if (secondary) {
        list.SetPipelineState(pipelines_.secondary_rays_.Get());
    } else {
        list.SetPipelineState(pipelines_.reflection_pipeline(plan.effective, instrument).Get());
    }
    {
        auto const detail = gpu_detail(list, "Specular trace draw");
        list.DrawInstanced(3U, 1U, 0U, 0U);
    }
    Device::transition(list, *targets_.reflections_.Get(), D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

void Renderer::draw_material_preview(ID3D12GraphicsCommandList& list, FrameOptions const& options) const {
    Device::transition(list, *targets_.material_preview_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE,
                       D3D12_RESOURCE_STATE_RENDER_TARGET);
    auto const target = rtvs_.cpu(6U);
    auto const depth = dsvs_.cpu(2U);
    list.OMSetRenderTargets(1U, &target, FALSE, nullptr);
    list.ClearRenderTargetView(target, empty_background.data(), 0U, nullptr);
    std::array<std::uint32_t, pass_constant_count> const parameters{material_channel(options.output)};
    list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, parameters.data(), 0U);
    list.SetPipelineState(options.software_primary() ? pipelines_.primary_material_pipeline_.Get() : pipelines_.visibility_material_.Get());
    {
        auto const detail = gpu_detail(list, "Material preview draw");
        list.DrawInstanced(3U, 1U, 0U, 0U);
    }
    if (options.visibility_buffer() && scene_.has_nontriangles()) {
        list.OMSetRenderTargets(1U, &target, FALSE, &depth);
        auto const scope = gpu_detail(list, "Point and line material preview");
        scene_.draw(list, camera_culling_, pipelines_.tail(pipelines_.material_pipeline_), false, true);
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
    auto const& frame = plan.effective;
    bool const  diffuse = diffuse_inputs(frame);
    list.SetPipelineState(diffuse ? pipelines_.screen_diffuse_composition_pipeline_.Get() : pipelines_.composition_pipeline_.Get());
    // Lighting is always available as the reflection source (t125).
    list.SetGraphicsRootDescriptorTable(
        1U, srvs_.gpu(frame.needs_specular_response() ? specular_response_srv : static_cast<unsigned>(Output::Lighting)));
    list.SetGraphicsRootDescriptorTable(3U, srvs_.gpu(static_cast<unsigned>(Output::Reflections)));
    if (diffuse) {
        list.SetGraphicsRootDescriptorTable(4U, srvs_.gpu(static_cast<unsigned>(Output::BaseColor)));
        list.SetGraphicsRootDescriptorTable(5U, srvs_.gpu(screen_diffuse_response_srv));
    }
    std::array<std::uint32_t, pass_constant_count> const options{
        plan.composite_reflections ? 1U : 0U,
        std::bit_cast<std::uint32_t>(frame.ssil_radius),
        std::bit_cast<std::uint32_t>(frame.uses_screen_diffuse() ? frame.ssil_strength : 0.0F),
        frame.needs_specular_response() ? 1U : 0U,
        static_cast<unsigned>(frame.indirect_debug),
        frame.specular_indirect == scene::SpecularIndirect::RayTraced ? 1U : 0U};
    list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, options.data(), 0U);
    {
        auto const detail = gpu_detail(list, "Composition draw");
        list.DrawInstanced(3U, 1U, 0U, 0U);
    }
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

void Renderer::draw_view_layers(ID3D12GraphicsCommandList& list, FrameOptions const& options, XMMATRIX const& camera_view,
                                XMMATRIX const& clip) const {
    auto const layers = scene_.view_layers(camera_view, options.gpu_frustum_culling ? &clip : nullptr);
    if (layers.empty())
        return;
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
    std::array<std::uint32_t, pass_constant_count> const parameters{
        traces_shadows(options.technique) ? 1U : 0U, shadow_filter_mode(options.technique),
        maps_shadows(options.technique) && shadows_.has_local_views() ? 1U : 0U, std::bit_cast<std::uint32_t>(options.shadow_filter_scale)};
    list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, parameters.data(), 0U);
    auto& kernels = pipelines_.layer_kernels(options);
    for (auto const layer : layers) {
        auto const layer_scope = gpu_detail(list, [&] {
            auto const& instance = scene_.source_instances()[layer.row];
            auto const& material = instance.material;
            auto const  kind = layer.kind == ViewLayerKind::Refraction          ? "Refraction"
                               : layer.kind == ViewLayerKind::BlendedRefraction ? "Blended refraction"
                                                                                : "Blend";
            return std::format("{} · entity {} · row {} · {} indices · opacity {:.3f}{} · {}", kind, instance.id, layer.row,
                               instance.mesh->indices.size(), material.opacity, material.base_color_texture.image ? " × texture" : "",
                               instance.accepts_back_faces() ? "two-sided" : "one-sided");
        });
        auto*      layer_pipeline = layer.kind == ViewLayerKind::Refraction ? kernels.refractive.Get() : kernels.ordered.Get();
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
            {
                auto const detail = gpu_detail(list, "Refraction depth");
                scene_.draw_view_layer(list, layer.row, pipelines_.geometry(pipelines_.blended_refraction_depth_pipeline_.Get()));
            }
            list.OMSetRenderTargets(graphics::d3d_uint<target.size()>(), target.data(), FALSE, &section_dsv);
            list.SetPipelineState(kernels.blended.Get());
            layer_pipeline = kernels.blended.Get();
        } else {
            list.OMSetRenderTargets(graphics::d3d_uint<target.size()>(), target.data(), FALSE, &depth);
            list.SetPipelineState(layer_pipeline);
        }
        {
            auto const detail = gpu_detail(list, "Layer shading");
            scene_.draw_view_layer(list, layer.row, pipelines_.geometry(layer_pipeline),
                                   options.gpu_frustum_culling && layer.kind == ViewLayerKind::Blend ? &clip : nullptr);
        }
    }
    Device::transition(list, *targets_.composited_radiance_.Get(), writable, sampled);
    Device::transition(list, *targets_.surface_id_.Get(), writable, sampled);
}

void Renderer::draw_preview(ID3D12GraphicsCommandList& list, FramePlan const& plan, PreviewInputs const& inputs, Bounds const* selection,
                            std::span<OverlayTriangle const> const overlay, PreviewLayer const layer) const {
    auto const& options = plan.effective;
    bool const  available = plan.available();
    auto const  output = plan.requested.output;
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
        list.SetGraphicsRootDescriptorTable(3U, srvs_.gpu(cluster_output(output) ? cluster_preview_srv : eye_adaptation_srv));
        PreviewConstants const constants{.mode = outputs[index].preview_mode,
                                         .exposure_ev =
                                             trace_output(output) ? (options.software_primary() ? 3.F : 2.F) : options.exposure_ev,
                                         .eye_adaptation = options.eye_adaptation ? 1U : 0U,
                                         .camera_near = inputs.near_distance_m,
                                         .camera_far = inputs.far_distance_m,
                                         .low_light_desaturation = options.low_light_desaturation};
        list.SetGraphicsRoot32BitConstants(2U, pass_constant_count, &constants, 0U);
        {
            auto const detail = gpu_detail(list, "Display transform");
            list.DrawInstanced(3U, 1U, 0U, 0U);
        }
    }
    if (available && selection != nullptr && output != Output::ShadowMap && layer != PreviewLayer::Scene) {
        std::array const bounds{selection->min.x, selection->min.y, selection->min.z, 0.0F,
                                selection->max.x, selection->max.y, selection->max.z, 0.0F};
        list.SetPipelineState(pipelines_.outline_pipeline_.Get());
        list.SetGraphicsRoot32BitConstants(2U, graphics::d3d_uint<bounds.size()>(), bounds.data(), 0U);
        list.IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_LINELIST);
        {
            auto const detail = gpu_detail(list, "Selection bounds");
            list.DrawInstanced(24U, 1U, 0U, 0U);
        }
    }
    if (output != Output::ShadowMap && layer != PreviewLayer::Scene) {
        draw_viewport_overlay(list, pipelines_.overlay_pipeline_.Get(), overlay);
    }
    Device::transition(list, *image, D3D12_RESOURCE_STATE_RENDER_TARGET, PreviewTexture::state);
}

void Renderer::require_frame_products() const {
    if (recorded_scene_revision_ != scene_revision_ || interrupted_->load() || !last_plan_.executes(Stage::Preview)) {
        throw std::logic_error("Draw a frame before capturing its products.");
    }
}

std::vector<std::uint8_t> Renderer::capture() {
    require_frame_products();
    return graphics_.read_rgba(*targets_.preview_.Get(), PreviewTexture::state);
}

CullingDecisions Renderer::capture_culling_decisions() {
    require_frame_products();
    if (!camera_culling_)
        throw std::logic_error("No camera culling for this frame.");
    return scene_.capture_culling_decisions();
}

std::vector<unsigned> Renderer::capture_culling_counts() {
    require_frame_products();
    if (!camera_culling_) {
        throw std::logic_error("The current frame did not execute GPU camera culling.");
    }
    return scene_.capture_culling_counts();
}

SecondaryMeasurements Renderer::capture_secondary() {
    require_frame_products();
    auto const completed = latest_completed_frame();
    if (!completed || completed->frame_id != last_recorded_frame_id_ || completed->scene_revision != scene_revision_ ||
        !last_plan_.effective.secondary.measure) {
        throw std::logic_error("No secondary measurements for this publication.");
    }
    return secondary_.capture(graphics_, last_plan_.indirect.probe_updates);
}

std::vector<std::uint8_t> Renderer::capture_receiver_lights() {
    require_frame_products();
    if (!last_plan_.executes(Stage::ReceiverLights)) {
        throw std::logic_error("The current frame did not use receiver light lists.");
    }
    return graphics_.read_texture_2d(*targets_.receiver_lights_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
}

DepthPredictionCounts Renderer::capture_depth_prediction() {
    require_frame_products();
    if (last_plan_.effective.depth_prediction != DepthPrediction::Measure) {
        throw std::logic_error("The current frame did not measure previous-depth prediction.");
    }
    return scene_.capture_depth_prediction();
}

Renderer::VisibilityReadback Renderer::capture_visibility() {
    require_frame_products();
    if (last_plan_.effective.depth_only || !last_plan_.effective.visibility_buffer() || !last_plan_.executes(Stage::DepthPrepass)) {
        throw std::logic_error("The current frame has no visibility buffer.");
    }
    return {graphics_.read_texture_2d(*targets_.view_depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE),
            graphics_.read_texture_2d(*targets_.visibility_buffer_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE)};
}

std::vector<std::vector<unsigned>> Renderer::capture_shadow_culling_counts() {
    require_frame_products();
    return scene_.capture_shadow_counts();
}

std::vector<std::uint8_t> Renderer::read_visibility_identities() {
    require_frame_products();
    if (last_plan_.effective.depth_only || !last_plan_.effective.visibility_buffer() || !last_plan_.executes(Stage::DepthPrepass))
        throw std::logic_error("The current frame has no visibility buffer.");
    // A queued draw may still be in flight. Its readback orders completion
    // before we validate the publication used for the row-to-ID mapping.
    auto const bytes = graphics_.read_texture_2d(*targets_.visibility_buffer_.Get(), D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    auto const completed = latest_completed_frame();
    if (!completed || completed->frame_id != last_recorded_frame_id_ || completed->scene_revision != scene_revision_)
        throw std::logic_error("Visibility IDs belong to a different publication.");

    if (bytes.size() != static_cast<std::size_t>(targets_.width_) * targets_.height_ * 8U)
        throw std::runtime_error("Unexpected visibility readback size.");
    return bytes;
}

GeometryTrace Renderer::capture_geometry_trace() {
    GeometryTrace trace;
    auto const    ids = read_visibility_identities();
    auto const    completed = latest_completed_frame();
    if (!completed || completed->frame_id != last_recorded_frame_id_ || completed->scene_revision != scene_revision_)
        throw std::logic_error("Geometry trace belongs to another frame.");
    trace.camera = completed->context.camera_revision;
    trace.world = world_revision();
    trace.publication = scene_revision_;
    scene_.trace_geometry(trace, lod_source_ ? std::span(lod_source_->sections) : std::span<SceneInstance const>{});
    // Each indirect range addresses a contiguous subset of the row-local
    // triangle stream. Count the winning IDs before mapping to source faces.
    std::vector<std::vector<std::size_t>> ranges;
    if (camera_culling_) {
        trace.culling = capture_culling_decisions();
        ranges.resize(trace.rows.size());
        auto const& commands = trace.culling->rows;
        trace.command_pixels.resize(commands.size());
        for (std::size_t i = 0; i < commands.size(); ++i) {
            auto const& command = commands[i];
            ranges.at(command.source_row).push_back(i);
            if (command.submitted)
                trace.rows.at(command.source_row).submitted_indices += command.index_count;
        }
    }
    for (std::size_t offset = 0; offset < ids.size(); offset += 8U) {
        std::array<unsigned, 2> id{};
        std::memcpy(id.data(), ids.data() + offset, sizeof(id));
        if (!id[0])
            continue;
        auto const slot = id[0] - 1U;
        ++trace.rows.at(slot).winning_pixels;
        if (!trace.culling)
            continue;
        auto const& commands = trace.culling->rows;
        auto const& indices = ranges.at(slot);
        auto const  corner = (id[1] & 0x7fffffffU) * 3U;
        auto const  found = std::ranges::lower_bound(indices, corner, {},
                                                     [&](std::size_t i) { return commands[i].first_index + commands[i].index_count - 1U; });
        if (found == indices.end() || commands[*found].first_index > corner)
            throw std::logic_error("Visibility triangle outside camera command ranges.");
        ++trace.command_pixels[*found];
    }
    return trace;
}

std::vector<Renderer::SourceHit> Renderer::capture_source_hits() {
    auto const             bytes = read_visibility_identities();
    auto const             rows = scene_.source_instances();
    std::vector<SourceHit> hits(bytes.size() / 8U);
    for (std::size_t i = 0; i < hits.size(); ++i) {
        std::array<unsigned, 2> id{};
        std::memcpy(id.data(), bytes.data() + 8U * i, 8U);
        if (!id[0])
            continue;
        if (id[0] > rows.size())
            throw std::runtime_error("Visibility identity exceeds the current publication.");
        auto const& row = rows[id[0] - 1];
        hits[i] = {row.id, row.foliage_owner, row.primitive, RenderScene::source_triangle(row, id[1] & 0x7fffffffU), bool(id[1] >> 31U)};
    }
    return hits;
}

SurfaceIdImage Renderer::capture_surface_ids() {
    require_frame_products();
    if (!includes(last_plan_.pass(Stage::Surface).writes, FrameProduct::SurfaceId) && !last_plan_.executes(Stage::ViewLayers)) {
        // Triangle visibility already stores the original source row. Only a
        // readback client needs the conversion to entity IDs on this path.
        auto const     bytes = read_visibility_identities();
        auto const     rows = scene_.source_instances();
        SurfaceIdImage image{.width = targets_.width_,
                             .height = targets_.height_,
                             .pixels = std::vector<scene::EntityId>(static_cast<std::size_t>(targets_.width_) * targets_.height_)};
        for (std::size_t pixel = 0; pixel < image.pixels.size(); ++pixel) {
            std::uint32_t row;
            std::memcpy(&row, bytes.data() + 8U * pixel, sizeof(row));
            if (row > rows.size())
                throw std::runtime_error("Visibility identity exceeds the current publication.");
            if (row)
                image.pixels[pixel] = rows[row - 1U].id;
        }
        return image;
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

static platform::LinearImage capture_scalar_output(graphics::Device& device, FramePlan const& plan, Output output, ID3D12Resource* target) {
    bool const  depth = output == Output::ShadowMap;
    auto const  product = depth                          ? FrameProduct::DirectionalShadow
                          : output == Output::Visibility ? FrameProduct::Visibility
                                                         : FrameProduct::Occlusion;
    auto const& pass = plan.pass(depth ? Stage::Shadow : output == Output::Visibility ? Stage::Visibility : Stage::Occlusion);
    if (!target || !plan.available() || plan.requested.output != output || plan.output_product != product || !pass.required ||
        !includes(pass.writes, product) || (!pass.execute && !includes(plan.published, product)))
        throw std::logic_error("The current frame has no requested scalar diagnostic.");

    // The directional base map is independent of viewport dimensions. Preserve its
    // device depth exactly. Receiver masks are the same normalized R8 values sampled by PreviewPixel.
    auto const desc = target->GetDesc();
    if (desc.Format != (depth ? DXGI_FORMAT_R32_TYPELESS : DXGI_FORMAT_R8_UNORM))
        throw std::logic_error("Unexpected scalar diagnostic format.");
    auto const bytes = device.read_texture_2d(*target, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    auto const width = static_cast<unsigned>(desc.Width);
    auto const count = static_cast<std::size_t>(width) * desc.Height;
    if (bytes.size() != count * (depth ? sizeof(float) : 1U))
        throw std::runtime_error("Scalar diagnostic readback size does not match the render target.");
    platform::LinearImage image{width, desc.Height, std::vector<float>(count * 4U, 1.F)};
    for (std::size_t i = 0; i < count; ++i) {
        auto* rgb = image.pixels.data() + i * 4U;
        if (depth)
            std::memcpy(rgb, bytes.data() + i * sizeof(float), sizeof(float));
        else
            rgb[0] = static_cast<float>(bytes[i]) / 255.F;
        rgb[1] = rgb[2] = rgb[0];
    }
    return image;
}

platform::LinearImage Renderer::capture_linear(Output const output) {
    require_frame_products();
    constexpr auto sampled = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    if (output == Output::ShadowMap || output == Output::Visibility || output == Output::Occlusion)
        return capture_scalar_output(graphics_, last_plan_, output,
                                     output == Output::ShadowMap    ? shadows_.directional_base_map()
                                     : output == Output::Visibility ? targets_.visibility_.Get()
                                                                    : targets_.occlusion_.Get());
    if (contribution_output(output) || radiance_output(output) || trace_output(output)) {
        if (last_plan_.requested.output != output || !last_plan_.available())
            throw std::logic_error("The requested diagnostic was not rendered.");
        auto result = capture_linear(output_source(output));
        if (radiance_output(output))
            transform_radiance_output(output, result.pixels);
        if (trace_output(output))
            transform_trace_output(output, result, last_plan_.effective, last_camera_, last_inverse_view_projection_);
        return result;
    }
    if (output == Output::SurfaceId && (!last_plan_.effective.visibility_buffer() || last_plan_.availability.has_nontriangles)) {
        // Only triangle visibility retains primitive and face in this product.
        // Mark unavailable channels explicitly, since primitive zero is valid.
        auto const            ids = capture_surface_ids();
        platform::LinearImage image{ids.width, ids.height, std::vector<float>(ids.pixels.size() * 4U)};
        for (std::size_t i = 0; i < ids.pixels.size(); ++i) {
            auto const id = ids.pixels[i];
            if (id > (1U << 24U))
                throw std::overflow_error("Use integer surface readback for IDs outside exact float range.");
            if (id) {
                image.pixels[i * 4] = static_cast<float>(id);
                image.pixels[i * 4 + 1] = image.pixels[i * 4 + 2] = -1.F;
                image.pixels[i * 4 + 3] = 1.F;
            }
        }
        return image;
    }
    if (output == Output::Depth || output == Output::SurfaceId || visibility_output(output)) {
        bool const depth = output == Output::Depth;
        if (!last_plan_.has_camera_depth() || (!depth && (!last_plan_.effective.visibility_buffer() || last_plan_.effective.depth_only ||
                                                          last_plan_.availability.has_nontriangles)))
            throw std::logic_error("The current frame has no requested triangle coverage.");
        auto const bytes = depth ? graphics_.read_texture_2d(*targets_.view_depth_.Get(), D3D12_RESOURCE_STATE_DEPTH_WRITE)
                                 : graphics_.read_texture_2d(*targets_.visibility_buffer_.Get(), sampled);
        auto const count = static_cast<std::size_t>(targets_.width_) * targets_.height_;
        if (bytes.size() != count * (depth ? 4U : 8U))
            throw std::runtime_error("Unexpected geometry readback size.");
        auto const rows = scene_.source_instances();
        if (!depth) {
            auto const completed = latest_completed_frame();
            if (!completed || completed->frame_id != last_recorded_frame_id_ || completed->scene_revision != scene_revision_)
                throw std::logic_error("Visibility IDs belong to a different publication.");
        }
        std::optional<ClusterPreview> clusters;
        if (cluster_output(output))
            clusters.emplace(scene_revision_, rows);
        platform::LinearImage image{targets_.width_, targets_.height_, std::vector<float>(count * 4U, 1.F)};
        for (std::size_t i = 0; i < count; ++i) {
            auto* rgb = image.pixels.data() + i * 4U;
            if (depth) {
                std::memcpy(rgb, bytes.data() + i * 4U, 4U);
                rgb[1] = rgb[2] = rgb[0];
            } else {
                // Multiple page rows can represent one entity. Primitive indices remain page-local.
                std::array<unsigned, 2> id{};
                std::memcpy(id.data(), bytes.data() + i * 8U, 8U);
                auto const primitive = id[1] & 0x7fffffffU;
                if (id[0] > rows.size())
                    throw std::runtime_error("Visibility row outside current publication.");
                if (id[0] && (!rows[id[0] - 1].mesh || primitive >= rows[id[0] - 1].mesh->indices.size() / 3))
                    throw std::runtime_error("Primitive outside published mesh.");
                if (clusters) {
                    auto const hit = id[0] ? clusters->lookup(id[0] - 1, primitive) : ClusterPreview::Entry{};
                    if (id[0] > (1U << 24U) || hit[0] > (1U << 24U))
                        throw std::overflow_error("Cluster identity outside exact float range.");
                    rgb[0] = static_cast<float>(id[0]);
                    rgb[1] = static_cast<float>(hit[0]);
                    rgb[2] = static_cast<float>(hit[1]);
                    continue;
                }
                if (output == Output::SourceCorrespondence) {
                    bool const proxy = id[0] && RenderScene::source_triangle(rows[id[0] - 1], primitive) == ~0U;
                    rgb[0] = proxy ? 1.F : 0.F;
                    rgb[1] = !id[0] ? 0.F : proxy ? .5F : .75F;
                    rgb[2] = id[0] && !proxy ? 1.F : 0.F;
                    continue;
                }
                if (output == Output::PageResidency) {
                    // R = backing, G = one-based page, B = published mesh LOD.
                    // Alpha separates unpaged geometry from the background.
                    auto const* row = id[0] ? &rows[id[0] - 1] : nullptr;
                    rgb[0] = row ? static_cast<float>(row->page_residency) : 0.F;
                    rgb[1] = row && row->page_residency != scene::PageResidency::Unpaged ? static_cast<float>(row->mesh_page) : 0.F;
                    rgb[2] = row ? static_cast<float>(row->static_mesh_lod) : 0.F;
                    rgb[3] = row ? 1.F : 0.F;
                    continue;
                }
                // Numeric visibility views preserve the complete hit. Surface ID
                // alone maps the publication row back to its stable entity.
                auto const entity = visibility_output(output) ? id[0] : id[0] ? rows[id[0] - 1].id : 0;
                if (entity > (1U << 24U) || primitive > (1U << 24U))
                    throw std::overflow_error("Use raw visibility readback for IDs outside exact float range.");
                rgb[0] = static_cast<float>(entity);
                rgb[1] = static_cast<float>(primitive);
                rgb[2] = static_cast<float>(id[1] >> 31U);
                if (output == Output::SurfaceId)
                    rgb[3] = entity ? 1.F : 0.F;
            }
        }
        return image;
    }
    if (output == Output::Lighting && last_plan_.executes(Stage::Upscaling))
        return graphics::read_hdr_texture(graphics_, *fsr_.output(), sampled);
    if (attribute_output(output) || output == Output::BaseColor || output == Output::Roughness || output == Output::Metallic ||
        output == Output::Emission) {
        if (last_plan_.effective.output != output || !last_plan_.executes(Stage::Materials))
            throw std::logic_error("The current frame has no requested material or vertex preview.");
        return graphics::read_hdr_texture(graphics_, *targets_.material_preview_.Get(), sampled);
    }
    if (output == Output::Normals) {
        if (!includes(last_plan_.pass(Stage::Surface).writes, FrameProduct::SurfaceNormals)) {
            throw std::logic_error("The current frame has no surface normals.");
        }
        // Preserve signed world-space XYZ and linear roughness W. The display
        // preview remaps normals into RGB and cannot serve as a numeric oracle.
        return graphics::read_hdr_texture(graphics_, *targets_.normals_.Get(), sampled);
    }
    if (output == Output::MotionVectors) {
        if (!includes(last_plan_.pass(Stage::Surface).writes, FrameProduct::MotionVectors)) {
            throw std::logic_error("The current frame has no motion vectors.");
        }
        return graphics::read_hdr_texture(graphics_, *targets_.motion_.Get(), sampled);
    }
    if (output == Output::Reflections && last_plan_.executes(Stage::Reflections)) {
        return graphics::read_hdr_texture(graphics_, *targets_.reflections_.Get(), sampled);
    }
    // Interactive transport shares the integrator but cannot supply a reference image.
    if ((output == Output::Lighting || (output == Output::PathReference && last_plan_.requested.output == output)) &&
        last_plan_.available() && last_plan_.pass(Stage::Reference).required) {
        if (auto* image = history_.resolved_path()) {
            auto result = graphics::read_hdr_texture(graphics_, *image, sampled);
            // The private fourth history channel can hold a proposal ID.
            if (last_plan_.effective.direct_light_sampling == scene::DirectLightSampling::ReservoirReuse) {
                for (std::size_t i = 3; i < result.pixels.size(); i += 4) {
                    result.pixels[i] = 1.F;
                }
            }
            return result;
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
