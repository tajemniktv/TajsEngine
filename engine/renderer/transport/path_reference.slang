#ifndef TAJS_ALL_HIT_LIGHTS
#define TAJS_ALL_HIT_LIGHTS 0
#endif
#ifndef TAJS_RAY_DIAGNOSTICS
#define TAJS_RAY_DIAGNOSTICS 0
#endif

#if defined(TAJS_INSPECT_PATH)
import diagnostics.path_inspection;
#endif
import frame.frame_data;
import frame.atmosphere_view;
import diagnostics.ray_counters;
import frame.primary_surface;
import reconstruction.temporal_guides;
import transport.ray_query;
import transport.ray_surface;
import transport.path_dielectric;
import transport.path_scattering;
import transport.path_volume;
import transport.path_medium;
import transport.path_data;
import emitters.environment;
import emitters.lights;
import emitters.direct_sampling;
import transport.sample_sequence;
import emitters.mesh_lights;
import materials.pbr;
import materials.material_sampling;

cbuffer ReferenceCamera : register(b1)
{
    row_major float4x4 inverse_view_projection;
};

// Match RenderSettings' implementation limits.
static const uint path_max_bounces = 64u;
static const uint path_max_samples_per_frame = 32u;

float3 path_direct_lighting<let medium_transport : bool>(RayHit hit, RaySurfaceMaterial material, PathBoundary boundary,
        PathMedium incident_medium, PathMedium opposite_medium, PathMedium media[path_medium_capacity],
        uint medium_count, PathMedium background, float3 view, float bias, uint coverage_seed,
        bool primary_leg, inout uint winner)
{
    float3 result = 0.0;
    // Only the camera receiver is decomposed. Light transported through
    // a selected lobe retains the complete response of all later surfaces.
    if (primary_leg && !analytic_lighting_enabled())
        return 0.0;
    const SurfaceLobes enabled = {!primary_leg || direct_diffuse_enabled(),
            !primary_leg || direct_specular_enabled(), !primary_leg || transmission_enabled()};
    DirectLightSampler samples = direct_light_sampler(hit.position);
#if TAJS_ALL_HIT_LIGHTS
    resample_direct_lights(samples, material.geometric_normal, coverage_seed, false, (composable_controls & 64u) != 0u, winner);
#else
    const uint mode = (path_options.z >> 26u) & 3u;
    // Null interfaces preserve the primary receiver. Propose only a row,
    // then evaluate its full boundary response and medium connection below.
    if (primary_leg && mode != 0u)
        resample_direct_lights(samples, material.geometric_normal, coverage_seed, mode == 2u, false, winner);
#endif
    AnalyticLightSample candidate;
    [loop] while (next_direct_light(samples, candidate, true))
    {
        const float3 outgoing = candidate.direction;
        const float3 response = path_evaluate_direct(material.pbr, boundary,
                material.geometric_normal, view, outgoing, enabled);
        if (!any(response > 0.0))
        {
            continue;
        }
        const float side = dot(material.geometric_normal, outgoing) >= 0.0 ? 1.0 : -1.0;
        const float3 origin = shadow_ray_origin(hit.position, material.geometric_normal, outgoing, bias);
        const float maximum = shadow_ray_maximum(candidate.distance, bias);
        const bool shadows = composable_shadows_enabled() && candidate.light.shadows != 0u;
        if (!medium_transport)
        {
            // Ordinary opaque scenes need only material-aware binary visibility,
            // not nearest-hit material evaluation and copied medium stacks.
            if (shadows)
            {
                ray_counter_add(17u);
            }
            if (!shadows || !ray_shadowed(origin, outgoing, 0.0, maximum, coverage_seed ^ coverage_hash(candidate.row)))
            {
                result += response * candidate.incident;
#if defined(TAJS_INSPECT_PATH)
                inspect_direct(primary_leg, side < 0.0 && !material.pbr.hair, response * candidate.incident * samples.scale);
#endif
            }
            continue;
        }
        PathMedium connection_media[path_medium_capacity];
        [unroll] for (uint i = 0u; i < path_medium_capacity; ++i)
        {
            connection_media[i] = media[i];
        }
        uint connection_count = medium_count;
        PathMedium connection_background = background;
        if (side < 0.0 && !material.pbr.hair)
        {
            if (path_implicit_boundary(material.pbr))
            {
                if (boundary.exiting)
                {
                    --connection_count;
                }
                else if (connection_count < path_medium_capacity)
                {
                    connection_media[connection_count++] = opposite_medium;
                }
                else
                {
                    continue;
                }
            }
            else
            {
                path_set_current_medium(connection_media, connection_count, connection_background, opposite_medium);
            }
        }
        ray_counter_add(17u);
        const float3 connected = response * candidate.incident * medium_light_connection(origin, outgoing, maximum,
                connection_media, connection_count, connection_background,
                shadows, coverage_seed ^ coverage_hash(candidate.row));
        result += connected;
#if defined(TAJS_INSPECT_PATH)
        inspect_direct(primary_leg, side < 0.0 && !material.pbr.hair, connected * samples.scale);
#endif
    }
    return result * samples.scale;
}

SurfaceLobes path_indirect_lobes(bool primary_leg)
{
    const SurfaceLobes enabled = {!primary_leg || composable_diffuse_indirect_enabled(),
            !primary_leg || specular_indirect_enabled(), !primary_leg || transmission_enabled()};
    return enabled;
}

// The BSDF proposal must use the same eligibility as the light query
// even when the light sample is blocked or contributes zero.
bool path_samples_mesh<let medium_transport : bool>(SurfaceLobes enabled, uint mesh_light_count,
        RaySurfaceMaterial material, PathBoundary boundary, PathMedium incident_medium)
{
    const bool reflection = enabled.diffuse || enabled.specular;
    // Preserve the existing finite path integral: a sampled emitter
    // replaces a possible next surface hit, never an extra final bounce.
    // Transmission, fibers, and scattering media retain continuation.
    return reflection && mesh_light_count != 0u && !material.pbr.hair && !boundary.optical_only &&
            boundary.fraction == 0.0 && (!medium_transport || !any(path_medium_extinction(incident_medium) > 0.0));
}

float3 path_mesh_radiance(RayHit hit, RaySurfaceMaterial material, PathBoundary boundary, float3 view,
        float bias, uint mesh_light_count, uint random_state, SurfaceLobes enabled, bool volumes)
{
    // Draw from a fork so that continuation owns the path RNG.
    uint light_seed = path_hash(random_state ^ 0x7d19a68bu);
    float3 xi;
    xi.x = path_random(light_seed);
    xi.y = path_random(light_seed);
    xi.z = path_random(light_seed);
    return mesh_direct_lighting(mesh_light_count, hit.position + bias * material.geometric_normal,
            material, boundary, view, xi, light_seed, enabled, !volumes);
}

bool path_scatter<let optical_surface : bool, let medium_transport : bool, let inline_mesh : bool>(RayHit hit, RaySurfaceMaterial material,
        PathBoundary boundary, PathMedium incident_medium, float3 view, float bias, bool primary_leg,
        uint mesh_light_count, bool volumes, float3 throughput, inout float3 radiance, inout uint random_state,
        out float3 continuation, out float3 weight, out bool refracts, out float previous_reflection_pdf)
{
    continuation = weight = 0.0;
    refracts = false;
    previous_reflection_pdf = 0.0;
    const SurfaceLobes enabled = path_indirect_lobes(primary_leg);
    const bool reflection = enabled.diffuse || enabled.specular;
    if (!reflection && !(enabled.transmission && optical_surface))
        return false;
    const bool sample_mesh = path_samples_mesh<medium_transport>(enabled, mesh_light_count, material, boundary, incident_medium);
    if (inline_mesh && sample_mesh)
    {
        const float3 mesh = throughput * path_mesh_radiance(hit, material, boundary, view, bias, mesh_light_count, random_state, enabled, volumes);
        radiance += mesh;
#if defined(TAJS_INSPECT_PATH)
        inspect_mesh(primary_leg, mesh);
#endif
    }
    const float choice = path_random(random_state);
    const float sample_x = path_random(random_state);
    const float sample_y = path_random(random_state);
    const float interface_event = boundary.fraction > 0.0 ? path_random(random_state) : 0.0;
    if (!path_scatter_surface(material.pbr, boundary, material.geometric_normal, view, choice,
            float2(sample_x, sample_y), interface_event, continuation, weight, refracts, previous_reflection_pdf, enabled))
    {
        return false;
    }
#if defined(TAJS_INSPECT_PATH)
    if (primary_leg)
        inspect_continuation(!material.pbr.hair && dot(material.geometric_normal, continuation) < 0.0);
#endif
    if (!sample_mesh)
    {
        previous_reflection_pdf = 0.0;
    }
    return true;
}

bool path_roulette_enabled(uint bounce)
{
    uint first = (path_options.w >> 8u) & 255u;
    return first != 0u && bounce + 1u >= first;
}

float path_survival(float strength)
{
    return clamp(strength, float((path_options.w >> 16u) & 127u) / 100.0,
                 float((path_options.w >> 24u) & 127u) / 100.0);
}

bool path_survives(float3 weight, uint bounce, inout float3 throughput, inout uint random_state, out bool roulette)
{
    roulette = false;
    throughput *= weight;
    const float strength = pbr_max_component(throughput);
    if (!(strength > 0.0) || !all(isfinite(throughput)))
    {
        return false;
    }
    if (path_roulette_enabled(bounce))
    {
        const float survival = path_survival(strength);
        if (path_random(random_state) >= survival)
        {
            ray_counter_add(12u);
            roulette = true;
            return false;
        }
        throughput /= survival;
    }
    ray_counter_add(10u);
    return true;
}

#if defined(TAJS_INSPECT_PATH)
// PathSampleInspection in completed_frame.h. Only sample zero of this batch
// and only the initial camera segment may write the requested pixel.

void record_first_hit(uint2 pixel, bool raster, bool found, RayHit hit, RaySurfaceMaterial material)
{
    if (any(pixel != inspection.Load2(0)))
        return;
    inspection.Store2(8, uint2(found ? 2u : 1u, path_options.x));
    if (!found)
        return;
    inspection.Store4(16, uint4(hit.surface_row, raster ? 0xffffffffu : hit.source_triangle,
            hit.front_face ? 1u : 0u, raster ? 1u : 0u));
    inspection.Store4(32, asuint(float4(hit.position, material.pbr.roughness)));
    inspection.Store4(48, asuint(float4(material.pbr.base_color, material.pbr.metallic)));
    inspection.Store4(64, asuint(float4(material.pbr.normal, material.pbr.ior)));
    inspection.Store2(80, asuint(hit.uv0));
}
#endif

float3 path_sample<let optical_surface : bool, let medium_transport : bool>(float3 origin, float3 direction, float primary_minimum, float primary_maximum,
        uint bounce_limit, inout uint random_state, bool raster_primary, int2 pixel,
#if defined(TAJS_INSPECT_PATH)
        uint offset,
#endif
        inout uint winner)
{
#if defined(TAJS_INSPECT_PATH)
    select_sample(uint2(pixel), offset == 0u);
#endif
    ray_counter_add(8u);
    float3 radiance = 0.0;
    float3 throughput = 1.0;
    PathMedium media[path_medium_capacity] = {};
    uint medium_count = 0u;
    PathMedium background = path_air();
    const bool volumes = medium_transport && participating_media_enabled();
    if (volumes)
    {
        background = path_homogeneous_medium(camera_medium_absorption.rgb,
                camera_medium_scattering.rgb, camera_medium_absorption.w);
    }
    int color_channel = -1;
    uint bounce = 0u;
    uint null_crossings = 0u;
    bool first_segment = true;
    bool primary_leg = true;
    const float3 primary_origin = origin;
    const float3 primary_direction = direction;
    float atmosphere_distance = -1.0;
#if defined(TAJS_NO_MESH_PROPOSALS)
    // Eliminate the separate nearest-hit stack for explicit mesh proposals.
    // Continuation rays can still hit emitting surfaces.
    const uint mesh_light_count = 0u;
#else
    const uint mesh_light_count = (path_options.z >> 1u) & 0x1ffffffu;
#endif
    float previous_reflection_pdf = 0.0;
    float2 visible_range = float2(primary_minimum, primary_maximum);
    // Null crossings are topology traversal, not BSDF/phase events. Give them
    // an independent finite budget so a depth-one path can cross an entire fog slab.
    [loop] for (uint step = 0u; step < bounce_limit + (medium_transport ? 64u : 0u); ++step)
    {
        ray_counter_add(9u);
        RayHit hit = {};
        RaySurfaceMaterial material = {};
        bool found = false;
        const bool initial_segment = first_segment;
        if (initial_segment && raster_primary)
        {
            PrimarySurface primary;
            found = load_primary(pixel, primary);
            hit = primary.hit;
            material = primary.material;
            hit.distance = dot(hit.position - origin, direction);
        }
        else
        {
            // Camera clipping may bound the BVH query when there are no optical
            // or medium boundaries whose crossings must survive clipping.
            const float2 query_range = primary_leg && (!medium_transport || !path_complex_transport()) ?
                    visible_range : float2(0.0, unbounded_light_distance);
            found = path_options.z != 0u && ray_nearest(origin, direction, query_range.x, query_range.y,
                    hit, true, random_state, false, !volumes, false,
                    primary_leg ? visible_range : float2(0.0, unbounded_light_distance));
            if (found)
            {
                const bool emission = !primary_leg || surface_emission_enabled();
                material = medium_transport ? path_hit_material(hit, -direction, emission) :
                        ray_surface_material(hit, -direction, false, emission);
            }
        }
#if defined(TAJS_INSPECT_PATH)
        if (initial_segment && offset == 0u)
            record_first_hit(uint2(pixel), raster_primary, found, hit, material);
#endif
        first_segment = false;
        const bool closed = medium_transport && found && path_implicit_boundary(material.pbr);
        const bool exiting = closed && !hit.front_face;
        const bool explicit_optics = medium_transport && material.pbr.interface_ior > 0.0;
        const float material_ior = material.pbr.ior;
        const bool optical_valid = explicit_optics || material_ior >= 1.0;
        const float specular_share = optical_surface && optical_valid ? pbr_specular_transmission(material.pbr) : 0.0;
        const float dielectric_share = 1.0 - material.pbr.metallic;
        const float optical_fraction = dielectric_share * specular_share;
        const float diffuse_fraction = optical_surface ?
                dielectric_share * (1.0 - specular_share) * material.pbr.diffuse_transmission : 0.0;
        const bool transmits = optical_fraction > 0.0 || diffuse_fraction > 0.0;
        const bool tracked_boundary = exiting && medium_count > 0u && media[medium_count - 1u].instance == hit.surface_row;
        if (closed && material.pbr.dispersion > 0.0 && color_channel < 0 && (tracked_boundary || transmits))
        {
            color_channel = min(int(path_random(random_state) * 3.0), 2);
            const float selected = throughput[color_channel];
            throughput = 0.0;
            throughput[color_channel] = 3.0 * selected;
        }
        const float interface_ior = explicit_optics ? material.pbr.interface_ior :
                path_rgb_ior(max(1.0, material_ior), closed ? material.pbr.dispersion : 0.0, color_channel);
        bool inside = tracked_boundary;
        if (exiting && !inside && transmits)
        {
            if (!initial_segment || medium_count != 0u)
            {
                break;
            }
            // Preserve legacy glTF camera-inside inference. Explicit PBRT
            // camera media instead come from the authored camera component.
            PathMedium initial_medium = path_material_medium(material.pbr, hit.surface_row, interface_ior);
            initial_medium.entered_optically = diffuse_fraction == 0.0;
            media[medium_count++] = initial_medium;
            inside = true;
        }
        PathMedium incident_medium = path_air();
        // The optical stack still carries IOR and material Beer attenuation
        // in vacuum. Named media and free flight are independently optional.
        if (volumes || (medium_transport && medium_count > 0u))
        {
            incident_medium = path_current_medium(media, medium_count, background);
            const float distance = found ? hit.distance : unbounded_light_distance;
            const float3 extinction = volumes ? path_medium_extinction(incident_medium) : float3(0.0);
            if (volumes && any(incident_medium.scattering_albedo * extinction > 0.0))
            {
                const float channel_choice = color_channel < 0 ? path_random(random_state) : 0.0;
                const float distance_choice = path_random(random_state);
                const float optical = path_sample_optical_distance(extinction, channel_choice, distance_choice, color_channel);
                // In optical distance the RGB proposal and weights are the
                // homogeneous ones. The common density Jacobian cancels.
                const float2 segment = density_segment(incident_medium.density_field, origin, direction, distance, optical);
                const PathVolumeSample flight = path_sample_volume(extinction, incident_medium.scattering_albedo,
                        segment.x, channel_choice, distance_choice, color_channel);
                throughput *= flight.weight;
                if (flight.scattered)
                {
                    previous_reflection_pdf = 0.0;
                    ray_counter_add(11u);
                    const float3 collision = origin + direction * segment.y;
                    if (primary_leg)
                    {
                        atmosphere_distance = max(0.0, dot(collision - primary_origin, primary_direction));
                    }
                    const float strength = pbr_max_component(throughput);
                    if (!(strength > 0.0) || !all(isfinite(throughput)))
                    {
                        break;
                    }
                    const float3 scattered_light = throughput * path_volume_direct(collision, direction, media, medium_count, background, random_state);
                    radiance += scattered_light;
#if defined(TAJS_INSPECT_PATH)
                    if (primary_leg)
                        inspect_medium();
                    inspect_volume_light(scattered_light);
#endif
                    if (bounce + 1u == bounce_limit)
                    {
                        break;
                    }
                    const float phase_x = path_random(random_state);
                    const float phase_y = path_random(random_state);
                    const float3 continuation = path_sample_hg(direction, incident_medium.phase_g, float2(phase_x, phase_y));
                    if (path_roulette_enabled(bounce))
                    {
                        const float survival = path_survival(strength);
                        if (path_random(random_state) >= survival)
                        {
                            ray_counter_add(12u);
                            break;
                        }
                        throughput /= survival;
                    }
                    ++bounce;
                    primary_leg = false;
                    origin = collision;
                    direction = continuation;
                    continue;
                }
            }
            else
            {
                throughput *= path_medium_transmittance(incident_medium, origin, direction, distance);
            }
        }
        if (!found)
        {
            const bool show_environment = primary_leg ? visible_background_enabled() : environment_lighting_enabled();
            if (show_environment && (!medium_transport || medium_count == 0u || incident_medium.explicit_extinction))
            {
                const float3 miss = throughput * (primary_leg ? visible_environment_radiance(direction) : environment_radiance(direction));
                radiance += miss;
#if defined(TAJS_INSPECT_PATH)
                inspect_miss(primary_leg, miss);
#endif
            }
            break;
        }
        const float3 view = -direction;
        const float bias = ray_hit_bias(hit, material.geometric_normal, direction);
        const bool clipped_boundary = primary_leg && (hit.distance < visible_range.x || hit.distance > visible_range.y);
        if (medium_transport && (material.pbr.null_interface || clipped_boundary))
        {
            previous_reflection_pdf = 0.0;
            if (++null_crossings > 64u)
            {
                break;
            }
            path_set_current_medium(media, medium_count, background,
                    path_boundary_medium(material.pbr, hit.surface_row, hit.front_face, incident_medium));
            origin = hit.position + direction * bias;
            if (primary_leg)
            {
                visible_range -= hit.distance + bias;
            }
            continue;
        }
        if (primary_leg)
        {
            atmosphere_distance = max(0.0, dot(hit.position - primary_origin, primary_direction));
        }
        float emission_weight = 1.0;
        if (previous_reflection_pdf > 0.0 && any(material.emission > 0.0))
        {
            emission_weight = continuation_emission_weight(mesh_light_count, hit, direction, previous_reflection_pdf);
        }
        radiance += throughput * material.emission * emission_weight;
#if defined(TAJS_INSPECT_PATH)
        inspect_emission(primary_leg, throughput * material.emission * emission_weight,
                material.pbr.unlit ? throughput * material.pbr.base_color : float3(0.0));
        inspect_direct_throughput(throughput);
#endif
        if (material.pbr.unlit)
        {
            break;
        }

        PathBoundary boundary;
        boundary.optical_only = inside && incident_medium.entered_optically && diffuse_fraction == 0.0;
        boundary.fraction = optical_surface ? (boundary.optical_only ? 1.0 : optical_fraction) : 0.0;
        boundary.exiting = explicit_optics ? (!hit.front_face && !material.pbr.interface_thin) : inside;
        PathMedium opposite_medium = incident_medium;
        if (medium_transport)
        {
            opposite_medium = inside ? (medium_count > 1u ? media[medium_count - 2u] : background) :
                    (closed && transmits ? path_material_medium(material.pbr, hit.surface_row, interface_ior) : incident_medium);
            opposite_medium = path_boundary_medium(material.pbr, hit.surface_row, hit.front_face, opposite_medium);
        }
        if (explicit_optics)
        {
            const bool front = hit.front_face || material.pbr.interface_thin;
            boundary.interface_data = {front ? 1.0 : interface_ior, front ? interface_ior : 1.0,
                    interface_ior, material.pbr.interface_thin};
        }
        else
        {
            boundary.interface_data = {incident_medium.ior, inside ? opposite_medium.ior : interface_ior, material_ior, !closed};
        }
        if (boundary.fraction == 0.0 && pbr_thin_scatter(material.pbr) == 0.0)
        {
            material.pbr.transmission = 0.0;
        }
        radiance += throughput * path_direct_lighting<medium_transport>(hit, material, boundary, incident_medium, opposite_medium,
                media, medium_count, background, view, bias, random_state, primary_leg, winner);
        if (bounce + 1u == bounce_limit)
        {
            break;
        }
        float3 continuation, weight;
        bool refracts;
        if (!path_scatter<optical_surface, medium_transport, true>(hit, material, boundary, incident_medium, view, bias,
                primary_leg, mesh_light_count, volumes, throughput, radiance, random_state,
                continuation, weight, refracts, previous_reflection_pdf))
            break;
        const bool changes_side = dot(material.geometric_normal, continuation) < 0.0;
        if (medium_transport && changes_side && !material.pbr.hair)
        {
            if (closed)
            {
                if (inside)
                {
                    --medium_count;
                }
                else if (medium_count < path_medium_capacity)
                {
                    opposite_medium.entered_optically = refracts;
                    media[medium_count++] = opposite_medium;
                }
                else
                {
                    break;
                }
            }
            else
            {
                path_set_current_medium(media, medium_count, background, opposite_medium);
            }
        }
        bool roulette;
        if (!path_survives(weight, bounce, throughput, random_state, roulette))
            break;
        ++bounce;
        primary_leg = false;
        origin = hit.position + material.geometric_normal * (changes_side ? -bias : bias);
        direction = continuation;
    }
#if defined(TAJS_INSPECT_PATH)
    inspect_radiance(radiance);
#endif
    // A hidden camera miss has no sky pass, including its finite fog column.
    if (atmosphere_distance >= 0.0 || visible_background_enabled())
        radiance = view_atmosphere(radiance, primary_origin, primary_direction, atmosphere_distance);
    return all(isfinite(radiance)) ? max(radiance, 0.0) : float3(0.0);
}

Texture2D<float4> proposal_motion : register(t127);

// RGBA32F private alpha. Prefix 001 keeps the float finite, positive and
// below the ordinary row+2 encoding. Remaining bits: 14 reverse-depth,
// 1 physical face, 7 instance+1, 7 light. A zero instance is never valid.
uint proposal_surface(uint2 reference, float depth)
{
    if (reference.x == 0u || reference.x > 127u || !guide_geometry_depth(depth))
        return 0u;
    return 0x20000000u | (f32tof16(1.0 - depth) << 15u) | ((reference.y & 1u) << 14u) | (reference.x << 7u);
}

uint reproject_light(uint2 pixel, float2 uv, uint2 size)
{
    const float4 motion = proposal_motion.Load(int3(pixel, 0));
    const float2 previous_uv = uv + motion.xy;
    if (!guide_valid_motion(motion) || any(abs(motion.xy) > 0.125) ||
            any(previous_uv < 0.0) || any(previous_uv >= 1.0))
        return invalid_light_index;
    const uint2 previous = uint2(previous_uv * float2(size));
    // On a camera move the sample sequence restarts. A same-pixel lookup
    // would condition on the very RNG stream used by the fresh candidates.
    if (all(previous == pixel) || any(previous >= size))
        return invalid_light_index;
    const uint expected = proposal_surface(primary_reference.Load(int3(pixel, 0)), motion.z);
    const uint stored = asuint(pass_input.Load(int3(previous, 0)).a);
    return expected != 0u && (stored & ~127u) == expected ? stored & 127u : invalid_light_index;
}

RWTexture2D<float4> path_output : register(u0);
cbuffer PathRegion : register(b2)
{
    uint2 path_origin;
    uint2 path_extent;
};

// Stable sample IDs address persistent ray state. Keep the much larger,
// transient surface data out of generation and accumulation.
struct PathWork
{
    float3 origin;
    float3 direction;
    float2 range;
    float atmosphere_distance;
    float3 throughput;
    float3 radiance;
    uint rng;
    uint winner;
    float previous_pdf;
    uint found;
};
struct PathInteraction
{
    RayHit hit;
    RaySurfaceMaterial material;
};
RWStructuredBuffer<PathInteraction> interactions : register(u4);
RWStructuredBuffer<PathWork> paths : register(u1);
RWByteAddressBuffer queues : register(u2);
RWByteAddressBuffer dispatch_args : register(u3);
cbuffer PathIteration : register(b3)
{
    uint iteration;
    uint measure_paths;
};

// Each group owns one block of original samples. Compact empty blocks,
// preserving the lane assignment of every survivor within its block.
static const uint packet_size = ray_packet_size;
static const uint bounce_bytes = 32u; // PathBounceCounters
uint bounce_address() { return 8u + iteration * bounce_bytes; }

void count_paths(uint field, bool predicate)
{
    const uint count = WaveActiveCountBits(predicate);
    if (WaveIsFirstLane() && count != 0u)
    {
        uint ignored;
        queues.InterlockedAdd(bounce_address() + field * 4u, count, ignored);
    }
}

uint packet_count()
{
    return (path_extent.x * path_extent.y * (path_options.w & 255u) + packet_size - 1u) / packet_size;
}
uint queue_slot(uint side, uint index)
{
    return 8u + path_max_bounces * bounce_bytes + 8u * (side * packet_count() + index);
}

#if defined(TAJS_INSPECT_PATH)
void inspect_lane(uint id)
{
    select_sample(path_origin + uint2(id % path_extent.x, id / path_extent.x), id < path_extent.x * path_extent.y);
}
#endif

bool work_id(uint lane, out uint id)
{
    id = 0u;
    if (iteration == 0u)
    {
        if (lane >= path_extent.x * path_extent.y * (path_options.w & 255u))
            return false;
        id = lane;
        return true;
    }
    const uint side = iteration & 1u;
    uint2 packet = queues.Load2(queue_slot(side, lane / packet_size));
    uint bit = lane % packet_size;
    id = packet.x + bit;
    return (packet.y & (1u << bit)) != 0u;
}

[numthreads(1,1,1)]
void PathAdvance()
{
    uint side = iteration & 1u;
    queues.Store(4u * (1u - side), 0u);
    const uint groups = iteration == 0u ? packet_count() : queues.Load(4u * side);
    dispatch_args.Store3(0u, uint3(groups, 1u, 1u));
    if (measure_paths != 0u)
    {
        if (path_origin.y == 0u)
        {
            queues.Store4(bounce_address(), uint4(groups, 0u, 0u, 0u));
            queues.Store4(bounce_address() + 16u, uint4(0u));
        }
        else
            queues.Store(bounce_address(), queues.Load(bounce_address()) + groups);
    }
}

float4 trace_reference<let optical_surface : bool, let medium_transport : bool, let stage : int>(uint2 position, uint id)
{
    const uint first_sample = path_options.x;
    const uint sample_count = clamp((path_options.w & 255u), 1u, path_max_samples_per_frame);
    uint width, height;
    pass_input.GetDimensions(width, height);
    const uint2 pixel = position;
    // Derive primary rays from full-resolution pixel centers for both paths.
    // A compact viewport must not change jitter, raster hits or random streams.
    const float2 pixel_uv = (float2(pixel) + 0.5) / float2(width, height);
    const uint bounce_limit = clamp(path_options.y & 0xffu, 1u, path_max_bounces);
    const bool raster_primary = temporal_controls.y != 0.0 &&
            (!participating_media_enabled() || ((uint(camera_medium_scattering.w) & path_scene_medium_interfaces) == 0u &&
             !any(camera_medium_absorption.rgb > 0.0) && !any(camera_medium_scattering.rgb > 0.0)));
    // History is RGBA32F. Integer row + 2 is exact for every eligible table.
    // Only the proposal ID can cross frames, and only while history is valid.
    const bool reuse = ((path_options.z >> 26u) & 3u) == 2u;
    uint winner = invalid_light_index;
    if (reuse && first_sample != 0u)
    {
        const float stored = pass_input.Load(int3(pixel, 0)).a;
        winner = stored >= 2.0 ? uint(stored) - 2u : invalid_light_index;
        if ((asuint(stored) & 0xe0000000u) == 0x20000000u && (asuint(stored) & (127u << 7u)) != 0u)
            winner = asuint(stored) & 127u;
    }
    const bool tag = reuse && raster_primary && (path_options.z & 0x10000000u) != 0u;
    if (tag && (path_options.z & 0x20000000u) != 0u)
        winner = reproject_light(pixel, pixel_uv, uint2(width, height));
    const bool fresh = winner == invalid_light_index;
    float3 sum = 0.0;
    [loop] for (uint offset = 0u; offset < sample_count; ++offset)
    {
        const uint sample_index = first_sample + offset;
        uint random_state = path_hash(pixel.x ^ path_hash(pixel.y) ^ path_hash(sample_index + 1u) ^ path_hash(path_options.y >> 8u) ^ path_hash(0u));
        const float jitter_x = path_random(random_state);
        const float jitter_y = path_random(random_state);
        const float2 jitter = float2(jitter_x, jitter_y) - 0.5;
        const float2 sample_uv = raster_primary ? pixel_uv : pixel_uv + jitter / float2(width, height);
        float3 origin, direction;
        float near_distance, far_distance;
        camera_primary_ray(sample_uv, inverse_view_projection, origin, direction, near_distance, far_distance);
        if (stage == 0)
        {
            PathWork work = {};
            work.origin = origin;
            work.direction = direction;
            work.range = float2(near_distance, far_distance);
            work.atmosphere_distance = -1.0;
            work.throughput = 1.0;
            work.rng = random_state;
            work.winner = winner;
            const uint pixels = path_extent.x * path_extent.y;
            const uint slot = id + pixels * offset;
            paths[slot] = work;
            continue;
        }
        if (stage == 1)
        {
            PathWork work = paths[id + offset * path_extent.x * path_extent.y];
            winner = work.winner;
            float3 radiance = work.radiance;
#if defined(TAJS_INSPECT_PATH)
            select_sample(pixel, offset == 0u);
            inspect_radiance(radiance);
#endif
            if (work.atmosphere_distance >= 0.0 || visible_background_enabled())
                radiance = view_atmosphere(radiance, origin, direction, work.atmosphere_distance);
            sum += all(isfinite(radiance)) ? max(radiance, 0.0) : float3(0.0);
            continue;
        }
        sum += path_sample<optical_surface, medium_transport>(origin, direction, near_distance, far_distance,
                bounce_limit, random_state, raster_primary, int2(pixel),
#if defined(TAJS_INSPECT_PATH)
                offset,
#endif
                winner);
    }
    const float3 batch = sum / float(sample_count);
    float metadata = reuse && winner != invalid_light_index ? float(winner + 2u) : 1.0;
    // Only an independent draw may seed another view. Reused proposals
    // cannot chain back to their own source when a camera reverses.
    if (tag && fresh && winner < 128u)
    {
        const uint provenance = proposal_surface(primary_reference.Load(int3(pixel, 0)), primary_depth.Load(int3(pixel, 0)));
        if (provenance != 0u)
            metadata = asfloat(provenance | winner);
    }
    if (first_sample == 0u)
    {
        return float4(batch, metadata);
    }
    const float3 previous = pass_input.Load(int3(pixel, 0)).rgb;
    const float weight = float(sample_count) / (float(first_sample) + float(sample_count));
    return float4(lerp(previous, batch, weight), metadata);
}

void dispatch_path<let optical_surface : bool, let medium_transport : bool>(uint2 local)
{
    // Edge groups must not touch the next tile or advance its counters.
    if (any(local >= path_extent))
        return;
    const uint2 pixel = path_origin + local;
    path_output[pixel] = trace_reference<optical_surface, medium_transport, -1>(pixel, 0u);
}

[numthreads(8, 8, 1)]
void TraceReference(uint3 thread : SV_DispatchThreadID)
{
    dispatch_path<true, true>(thread.xy);
}

// Selected only for scenes and camera media proven to need no optical or volume
// transport. Specialization removes medium stacks while sharing BSDFs and RNG.
[numthreads(8, 8, 1)]
void TraceReferenceOpaque(uint3 thread : SV_DispatchThreadID)
{
    dispatch_path<false, false>(thread.xy);
}

#if TAJS_ALL_HIT_LIGHTS
[numthreads(8, 8, 1)]
void TraceReferenceAllHits(uint3 thread : SV_DispatchThreadID)
{
    dispatch_path<false, false>(thread.xy);
}
#if TAJS_RAY_DIAGNOSTICS
[numthreads(8, 8, 1)]
void TraceReferenceAllHitsCounters(uint3 thread : SV_DispatchThreadID)
{
    dispatch_path<false, false>(thread.xy);
}
#endif
#endif

// Non-index-matched legacy sheets retain their surface scattering in vacuum.
// Direct connections through their refracting lobe require a sampled path.
[numthreads(8, 8, 1)]
void TraceReferenceThin(uint3 thread : SV_DispatchThreadID)
{
    dispatch_path<true, false>(thread.xy);
}

#if TAJS_RAY_DIAGNOSTICS
[numthreads(8, 8, 1)]
void TraceReferenceCounters(uint3 thread : SV_DispatchThreadID)
{
    dispatch_path<true, true>(thread.xy);
}

[numthreads(8, 8, 1)]
void TraceReferenceOpaqueCounters(uint3 thread : SV_DispatchThreadID)
{
    dispatch_path<false, false>(thread.xy);
}

[numthreads(8, 8, 1)]
void TraceReferenceThinCounters(uint3 thread : SV_DispatchThreadID)
{
    dispatch_path<true, false>(thread.xy);
}
#endif

[numthreads(8,8,1)]
void PathGenerate(uint3 lane : SV_DispatchThreadID)
{
    static_assert(sizeof(PathWork) <= 80, "Check the path storage allocation");
    // Reserve room for DXIL widening bool fields to 32 bits.
    static_assert(sizeof(PathInteraction) <= 432, "Check the surface storage allocation");
    if (all(lane.xy < path_extent))
        trace_reference<false, false, 0>(path_origin + lane.xy, lane.y * path_extent.x + lane.x);
}

[numthreads(8,8,1)]
void PathAccumulate(uint3 lane : SV_DispatchThreadID)
{
    if (all(lane.xy < path_extent))
        path_output[path_origin + lane.xy] = trace_reference<false, false, 1>(path_origin + lane.xy, lane.y * path_extent.x + lane.x);
}

[numthreads(packet_size, 1, 1)]
void PathTraverse(uint3 lane : SV_DispatchThreadID, uint local : SV_GroupIndex)
{
#if defined(TAJS_SHARED_RAY_MASKS)
    ray_set_mask_column(local);
#endif
    uint id;
    if (!work_id(lane.x, id))
        return;
    PathWork work = paths[id];
    RayHit hit = {};
    bool found = path_options.z != 0u && ray_nearest(work.origin, work.direction, work.range.x, work.range.y,
            hit, true, work.rng, false, true, false, work.range);
    paths[id].found = found ? 1u : 0u;
    if (found)
        interactions[id].hit = hit;
}

uint path_mesh_count()
{
#if defined(TAJS_NO_MESH_PROPOSALS)
    return 0u;
#else
    return (path_options.z >> 1u) & 0x1ffffffu;
#endif
}

[numthreads(packet_size, 1, 1)]
void PathShade(uint3 lane : SV_DispatchThreadID)
{
    uint id;
    if (!work_id(lane.x, id))
        return;
    PathWork work = paths[id];
    const bool primary = iteration == 0u;
    RayHit hit = {};
    RaySurfaceMaterial material = {};
    bool found = work.found != 0u;
    if (primary && temporal_controls.y != 0.0)
    {
        const uint2 position = path_origin + uint2(id % path_extent.x, (id / path_extent.x) % path_extent.y);
        PrimarySurface surface;
        found = load_primary(int2(position), surface);
        hit = surface.hit;
        hit.distance = dot(hit.position - work.origin, work.direction);
        if (found)
            interactions[id].hit = hit;
        material = surface.material;
    }
    else if (found)
    {
        hit = interactions[id].hit;
        material = ray_surface_material(hit, -work.direction, false, !primary || surface_emission_enabled());
    }
#if defined(TAJS_INSPECT_PATH)
    inspect_lane(id);
    if (primary && id < path_extent.x * path_extent.y)
    {
        const uint2 pixel = path_origin + uint2(id % path_extent.x, id / path_extent.x);
        record_first_hit(pixel, temporal_controls.y != 0.0, found, hit, material);
    }
#endif
    if (measure_paths != 0u)
    {
        count_paths(1u, true);
        count_paths(2u, !found);
        count_paths(3u, found && material.pbr.unlit);
    }
    if (!found)
    {
        if (primary ? visible_background_enabled() : environment_lighting_enabled())
        {
            const float3 miss = work.throughput *
                    (primary ? visible_environment_radiance(work.direction) : environment_radiance(work.direction));
            paths[id].radiance = work.radiance + miss;
#if defined(TAJS_INSPECT_PATH)
            inspect_miss(primary, miss);
#endif
        }
        paths[id].found = 0u;
        return;
    }
    if (primary)
        paths[id].atmosphere_distance = max(0.0, dot(hit.position - work.origin, work.direction));
    float emission_weight = 1.0;
    if (work.previous_pdf > 0.0 && any(material.emission > 0.0))
        emission_weight = continuation_emission_weight(path_mesh_count(), hit, work.direction, work.previous_pdf);
    paths[id].radiance = work.radiance + work.throughput * material.emission * emission_weight;
#if defined(TAJS_INSPECT_PATH)
    inspect_emission(primary, work.throughput * material.emission * emission_weight,
            material.pbr.unlit ? work.throughput * material.pbr.base_color : float3(0.0));
#endif
    paths[id].found = material.pbr.unlit ? 0u : 1u;
    if (pbr_thin_scatter(material.pbr) == 0.0)
        material.pbr.transmission = 0.0;
    if (!material.pbr.unlit)
        interactions[id].material = material;
}

PathBoundary opaque_boundary(float ior)
{
    PathBoundary boundary = {};
    boundary.interface_data = {1.0, path_rgb_ior(max(1.0, ior), 0.0, -1), ior, true};
    return boundary;
}

[numthreads(packet_size, 1, 1)]
void PathShadow(uint3 lane : SV_DispatchThreadID, uint local : SV_GroupIndex)
{
#if defined(TAJS_SHARED_RAY_MASKS)
    ray_set_mask_column(local);
#endif
    uint id;
    if (!work_id(lane.x, id))
        return;
    PathWork work = paths[id];
    if (work.found == 0u)
        return;
    PathMedium media[path_medium_capacity] = {};
    PathInteraction surface = interactions[id];
    float bias = ray_hit_bias(surface.hit, surface.material.geometric_normal, work.direction);
#if defined(TAJS_INSPECT_PATH)
    inspect_lane(id);
    inspect_direct_throughput(work.throughput);
#endif
    uint winner = work.winner;
    paths[id].radiance = work.radiance + work.throughput * path_direct_lighting<false>(surface.hit, surface.material,
            opaque_boundary(surface.material.pbr.ior), path_air(), path_air(), media, 0u, path_air(), -work.direction,
            bias, work.rng, iteration == 0u, winner);
    paths[id].winner = winner;
}

[numthreads(packet_size, 1, 1)]
void PathMeshLight(uint3 lane : SV_DispatchThreadID, uint local : SV_GroupIndex)
{
#if defined(TAJS_SHARED_RAY_MASKS)
    ray_set_mask_column(local);
#endif
    uint id;
    if (!work_id(lane.x, id))
        return;
    if (paths[id].found == 0u)
        return;
    PathInteraction surface = interactions[id];
    const PathBoundary boundary = opaque_boundary(surface.material.pbr.ior);
    const SurfaceLobes enabled = path_indirect_lobes(iteration == 0u);
    const uint count = path_mesh_count();
    if (!path_samples_mesh<false>(enabled, count, surface.material, boundary, path_air()))
        return;
    PathWork work = paths[id];
    float bias = ray_hit_bias(surface.hit, surface.material.geometric_normal, work.direction);
    const float3 mesh = work.throughput * path_mesh_radiance(surface.hit, surface.material,
            boundary, -work.direction, bias, count, work.rng, enabled, false);
    paths[id].radiance = work.radiance + mesh;
#if defined(TAJS_INSPECT_PATH)
    inspect_lane(id);
    inspect_mesh(iteration == 0u, mesh);
#endif
}

bool continue_path(uint id)
{
    if (paths[id].found == 0u)
        return false;
    PathWork work = paths[id];
    PathInteraction surface = interactions[id];
    float bias = ray_hit_bias(surface.hit, surface.material.geometric_normal, work.direction);
    float3 continuation, weight;
    bool refracts;
#if defined(TAJS_INSPECT_PATH)
    inspect_lane(id);
#endif
    bool scattered = path_scatter<false, false, false>(surface.hit, surface.material, opaque_boundary(surface.material.pbr.ior),
            path_air(), -work.direction, bias, iteration == 0u, path_mesh_count(), false,
            work.throughput, work.radiance, work.rng, continuation, weight, refracts, work.previous_pdf);
    bool roulette = false;
    bool survived = false;
    if (scattered)
        survived = path_survives(weight, iteration, work.throughput, work.rng, roulette);
    if (measure_paths != 0u)
    {
        count_paths(4u, !scattered);
        count_paths(5u, scattered && !survived && !roulette);
        count_paths(6u, roulette);
        count_paths(7u, survived);
    }
    if (!survived)
        return false;
    const bool changes_side = dot(surface.material.geometric_normal, continuation) < 0.0;
    paths[id].origin = surface.hit.position + surface.material.geometric_normal * (changes_side ? -bias : bias);
    paths[id].direction = continuation;
    paths[id].range = float2(0.0, unbounded_light_distance);
    paths[id].throughput = work.throughput;
    paths[id].rng = work.rng;
    paths[id].previous_pdf = work.previous_pdf;
    return true;
}

groupshared uint survivor_mask;

[numthreads(packet_size, 1, 1)]
void PathContinue(uint3 lane : SV_DispatchThreadID, uint local : SV_GroupIndex)
{
    uint id;
    bool alive = false;
    if (work_id(lane.x, id))
        alive = continue_path(id);

    // One output packet at most per input, including on devices with
    // subgroups smaller than 32. No inactive lane touches a path record.
    uint mask = WaveActiveBitOr(alive ? 1u << local : 0u);
    if (WaveGetLaneCount() < packet_size)
    {
        if (local == 0u)
            survivor_mask = 0u;
        GroupMemoryBarrierWithGroupSync();
        if (WaveIsFirstLane())
            InterlockedOr(survivor_mask, mask);
        GroupMemoryBarrierWithGroupSync();
        mask = survivor_mask;
    }
    if (local == 0u && mask != 0u)
    {
        const uint side = 1u - (iteration & 1u);
        uint index;
        queues.InterlockedAdd(side * 4u, 1u, index);
        queues.Store2(queue_slot(side, index), uint2(id, mask));
    }
}
