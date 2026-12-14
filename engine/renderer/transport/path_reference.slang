#ifndef TAJS_LIGHT_TRIAL
#define TAJS_LIGHT_TRIAL 0
#endif
#ifndef TAJS_RAY_DIAGNOSTICS
#define TAJS_RAY_DIAGNOSTICS 0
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
uint path_hash(uint input)
{
    const uint state = input * 747796405u + 2891336453u;
    const uint word =((state >>((state >> 28u) + 4u)) ^ state) * 277803737u;
    return(word >> 22u) ^ word;
}

float path_random(inout uint state)
{
    state = path_hash(state);
    return float(state >> 8u) *(1.0 / 16777216.0);
}

#if TAJS_LIGHT_TRIAL
// Count the conservative set first. Every excluded row has exactly zero
// incident light here. Rank samples include duplicates and preserve the
// exact mass of the 24-bit mapping, even for non-power-of-two populations.
void trial_light_rows(float3 position, uint count, uint seed, out uint population,
        out uint ranks[8], out uint rows[8])
{
    LightIterator iterator = light_iterator(position);
    const bool bounded = (composable_controls & 64u) != 0u && !iterator.linear;
    population = count;
    uint row;
    if (bounded)
    {
        population = 0u;
        LightIterator counter = iterator;
        [loop] while (next_light(counter, row))
        {
            ++population;
        }
    }
    uint state = path_hash(seed ^ 0xb793e1c5u);
    [unroll] for (uint i = 0u; i < 8u; ++i)
    {
        state = path_hash(state);
        ranks[i] = (state >> 8u) % max(population, 1u);
        rows[i] = ranks[i];
    }
    // A second traversal resolves all eight draws. No per-hit heap, list
    // truncation, or dependency on the first camera's screen coverage.
    if (bounded)
    {
        uint rank = 0u;
        [loop] while (next_light(iterator, row))
        {
            [unroll] for (uint i = 0u; i < 8u; ++i)
            {
                if (rank == ranks[i])
                {
                    rows[i] = row;
                }
            }
            ++rank;
        }
    }
}
#endif

// Conditional on any previous winner, propose seven fresh light rows and
// one copy of that winner. With no history all eight proposals are fresh.
// The balance denominator is the sum of their PMFs, including duplicate
// rows. No previous target, visibility or radiance survives into this sample.
float select_direct_light(float3 position, float3 normal, uint count, uint seed, bool reuse, inout uint winner)
{
    const uint prior = winner;
    const bool propose = reuse && prior < count;
    const uint independent = propose ? 7u : 8u;
    uint state = path_hash(seed ^ 0x4ab73c5du);
    float total = 0.0;
    float selected = 0.0;
    winner = invalid_light_index;
#if TAJS_LIGHT_TRIAL
    uint population;
    uint ranks[8];
    uint rows[8];
    trial_light_rows(position, count, seed, population, ranks, rows);
    if (population == 0u)
    {
        return 0.0;
    }
#else
    const uint population = count;
#endif
    ray_counter_add(15u, 8u);
    if (propose)
    {
        ray_counter_add(16u);
    }
    [loop] for (uint i = 0u; i < 8u; ++i)
    {
#if TAJS_LIGHT_TRIAL
        const uint row = rows[i];
        const uint rank = ranks[i];
#else
        state = path_hash(state);
        const uint row = i < independent ? (state >> 8u) % count : prior;
        const uint rank = row;
#endif
        // Account for the exact number of 24-bit values mapped to this row.
        const uint mass = 16777216u / population + (rank < 16777216u % population ? 1u : 0u);
        const float denominator = float(independent * mass) * (1.0 / 16777216.0) + (propose && row == prior ? 1.0 : 0.0);
        const AnalyticLight light = scene_lights[row];
        float3 outgoing, incident;
        float distance;
        if (!analytic_light_incident(light, position, outgoing, incident, distance))
        {
            continue;
        }
        // Keep support for non-Lambertian lobes on either side. The selected
        // light still uses the full scatter evaluation and exact visibility.
        const float score = max(0.05, abs(dot(normal, outgoing))) * max(incident.x, max(incident.y, incident.z));
        if (!(score > 0.0))
        {
            continue;
        }
        const float weight = score / denominator;
        total += weight;
        if (path_random(state) * total < weight)
        {
            winner = row;
            selected = score;
        }
    }
    return selected > 0.0 ? total / selected : 0.0;
}

float3 path_direct_lighting<let medium_transport : bool>(RayHit hit, RaySurfaceMaterial material, PathBoundary boundary,
        PathMedium incident_medium, PathMedium opposite_medium, PathMedium media[path_medium_capacity],
        uint medium_count, PathMedium background, float3 view, float bias, uint coverage_seed,
        bool initial_segment, bool primary_leg, inout uint winner)
{
    float3 result = 0.0;
    // Only the camera receiver is decomposed. Light transported through
    // a selected lobe retains the complete response of all later surfaces.
    if (primary_leg && !analytic_lighting_enabled())
        return 0.0;
    const SurfaceLobes enabled = {!primary_leg || direct_diffuse_enabled(),
            !primary_leg || direct_specular_enabled(), !primary_leg || transmission_enabled()};
    LightIterator iterator = light_iterator(hit.position);
#if TAJS_LIGHT_TRIAL
    const uint mode = 1u;
    const bool eligible = true;
#else
    const uint mode = (path_options.z >> 26u) & 3u;
    const bool eligible = initial_segment && mode != 0u;
#endif
    float scale = 1.0;
    const bool sample = eligible && iterator.light_count > 8u && iterator.light_count <= 16777214u &&
            (!medium_transport || !path_complex_transport());
    if (sample)
    {
        scale = select_direct_light(hit.position, material.geometric_normal, iterator.light_count, coverage_seed, mode == 2u, winner);
        if (!(scale > 0.0))
        {
            return 0.0;
        }
        iterator.linear = true;
        iterator.cursor = winner;
        iterator.light_count = winner + 1u;
    }
    uint index;
    [loop] while (next_light(iterator, index))
    {
        if (!sample)
        {
            ray_counter_add(15u);
        }
        const AnalyticLight light = scene_lights[index];
        float3 outgoing, incident;
        float distance;
        if (!analytic_light_incident(light, hit.position, outgoing, incident, distance))
        {
            continue;
        }
        const float3 response = path_evaluate_direct(material.pbr, boundary,
                material.geometric_normal, view, outgoing, enabled);
        if (!any(response > 0.0))
        {
            continue;
        }
        const float side = dot(material.geometric_normal, outgoing) >= 0.0 ? 1.0 : -1.0;
        const float3 origin = shadow_ray_origin(hit.position, material.geometric_normal, outgoing, bias);
        const float maximum = shadow_ray_maximum(distance, bias);
        const bool shadows = composable_shadows_enabled() && light.shadows != 0u;
        if (!medium_transport || !path_complex_transport())
        {
            // Ordinary opaque scenes need only material-aware binary visibility,
            // not nearest-hit material evaluation and copied medium stacks.
            if (shadows)
            {
                ray_counter_add(17u);
            }
            if (!shadows || !ray_shadowed(origin, outgoing, 0.0, maximum, coverage_seed ^ coverage_hash(index)))
            {
                result += response * incident;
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
            if (path_legacy_closed(material.pbr))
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
        result += response * incident * medium_light_connection(origin, outgoing, maximum,
                connection_media, connection_count, connection_background,
                shadows, coverage_seed ^ coverage_hash(index));
    }
    return result * scale;
}

float3 path_sample<let optical_surface : bool, let medium_transport : bool>(float3 origin, float3 direction, float primary_minimum, float primary_maximum,
        uint bounce_limit, inout uint random_state, bool raster_primary, int2 pixel, inout uint winner)
{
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
    const uint mesh_light_count = (path_options.z >> 1u) & 0x1ffffffu;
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
                material = ray_surface_material(hit, -direction, false, !primary_leg || surface_emission_enabled());
            }
        }
        first_segment = false;
        const bool closed = medium_transport && found && path_legacy_closed(material.pbr);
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
        const bool tracked_boundary = exiting && medium_count > 0u && media[medium_count - 1u].instance == hit.instance;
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
            PathMedium initial_medium = path_material_medium(material.pbr, hit.instance, interface_ior);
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
                    radiance += throughput * path_volume_direct(collision, direction, media, medium_count, background, random_state);
                    if (bounce + 1u == bounce_limit)
                    {
                        break;
                    }
                    const float phase_x = path_random(random_state);
                    const float phase_y = path_random(random_state);
                    const float3 continuation = path_sample_hg(direction, incident_medium.phase_g, float2(phase_x, phase_y));
                    if (bounce >= 2u)
                    {
                        const float survival = clamp(strength, 0.05, 0.95);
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
                radiance += throughput * (primary_leg ? visible_environment_radiance(direction) : environment_radiance(direction));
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
                    path_boundary_medium(material.pbr, hit.instance, hit.front_face, incident_medium));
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
                    (closed && transmits ? path_material_medium(material.pbr, hit.instance, interface_ior) : incident_medium);
            opposite_medium = path_boundary_medium(material.pbr, hit.instance, hit.front_face, opposite_medium);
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
                media, medium_count, background, view, bias, random_state, initial_segment, primary_leg, winner);
        if (bounce + 1u == bounce_limit)
        {
            break;
        }
        const SurfaceLobes enabled = {!primary_leg || composable_diffuse_indirect_enabled(),
                !primary_leg || specular_indirect_enabled(), !primary_leg || transmission_enabled()};
        const bool reflection = enabled.diffuse || enabled.specular;
        if (!reflection && !(enabled.transmission && optical_surface))
            break;
        // Preserve the existing finite path integral: a sampled emitter
        // replaces a possible next surface hit, never an extra final bounce.
        // Transmission, fibers, and scattering media retain continuation.
        const bool sample_mesh = reflection && mesh_light_count != 0u && !material.pbr.hair && !boundary.optical_only &&
                boundary.fraction == 0.0 && (!medium_transport || !any(path_medium_extinction(incident_medium) > 0.0));
        if (sample_mesh)
        {
            uint light_seed = path_hash(random_state ^ 0x7d19a68bu);
            float3 xi;
            xi.x = path_random(light_seed);
            xi.y = path_random(light_seed);
            xi.z = path_random(light_seed);
            radiance += throughput * mesh_direct_lighting(mesh_light_count, hit.position + bias * material.geometric_normal,
                    material, boundary, view, xi, light_seed, enabled, !volumes);
        }
        float3 continuation, weight;
        bool refracts;
        const float choice = path_random(random_state);
        const float sample_x = path_random(random_state);
        const float sample_y = path_random(random_state);
        const float interface_event = boundary.fraction > 0.0 ? path_random(random_state) : 0.0;
        if (!path_scatter_surface(material.pbr, boundary, material.geometric_normal, view, choice,
                float2(sample_x, sample_y), interface_event, continuation, weight, refracts, previous_reflection_pdf, enabled))
        {
            break;
        }
        if (!sample_mesh)
        {
            previous_reflection_pdf = 0.0;
        }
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
        throughput *= weight;
        const float strength = pbr_max_component(throughput);
        if (!(strength > 0.0) || !all(isfinite(throughput)))
        {
            break;
        }
        if (bounce >= 2u)
        {
            const float survival = clamp(strength, 0.05, 0.95);
            if (path_random(random_state) >= survival)
            {
                ray_counter_add(12u);
                break;
            }
            throughput /= survival;
        }
        ray_counter_add(10u);
        ++bounce;
        primary_leg = false;
        origin = hit.position + material.geometric_normal * (changes_side ? -bias : bias);
        direction = continuation;
    }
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

float4 trace_reference<let optical_surface : bool, let medium_transport : bool>(float4 position, float2 uv)
{
    const uint first_sample = path_options.x;
    const uint sample_count = clamp(path_options.w, 1u, path_max_samples_per_frame);
    uint width, height;
    pass_input.GetDimensions(width, height);
    const uint stride = uint(temporal_controls.z);
    const uint phase = uint(temporal_controls.w);
    const uint columns = min(width, stride);
    const uint2 pixel = uint2(position.xy) * stride + uint2(phase % columns, phase / columns);
    // Derive primary rays from full-resolution pixel centers for both paths.
    // A compact viewport must not change jitter, raster hits or random streams.
    const float2 pixel_uv = (float2(pixel) + 0.5) / float2(width, height);
    const uint bounce_limit = clamp(path_options.y, 1u, path_max_bounces);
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
        uint random_state = path_hash(pixel.x ^ path_hash(pixel.y) ^ path_hash(sample_index + 1u));
        const float jitter_x = path_random(random_state);
        const float jitter_y = path_random(random_state);
        const float2 jitter = float2(jitter_x, jitter_y) - 0.5;
        const float2 sample_uv = raster_primary ? pixel_uv : pixel_uv + jitter / float2(width, height);
        float3 origin, direction;
        float near_distance, far_distance;
        camera_primary_ray(sample_uv, inverse_view_projection, origin, direction, near_distance, far_distance);
        sum += path_sample<optical_surface, medium_transport>(origin, direction, near_distance, far_distance,
                bounce_limit, random_state, raster_primary, int2(pixel), winner);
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

float4 TraceReference(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    return trace_reference<true, true>(position, uv);
}

// Selected only for scenes and camera media proven to need no optical or volume
// transport. Specialization removes medium stacks while sharing BSDFs and RNG.
float4 TraceReferenceOpaque(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    return trace_reference<false, false>(position, uv);
}

#if TAJS_LIGHT_TRIAL
float4 TraceReferenceLightTrial(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    return trace_reference<false, false>(position, uv);
}
#if TAJS_RAY_DIAGNOSTICS
float4 TraceReferenceLightTrialCounters(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    return trace_reference<false, false>(position, uv);
}
#endif
#endif

// Non-index-matched legacy sheets retain their surface scattering in vacuum.
// Direct connections through their refracting lobe require a sampled path.
float4 TraceReferenceThin(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    return trace_reference<true, false>(position, uv);
}

#if TAJS_RAY_DIAGNOSTICS
float4 TraceReferenceCounters(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    return trace_reference<true, true>(position, uv);
}

float4 TraceReferenceOpaqueCounters(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    return trace_reference<false, false>(position, uv);
}

float4 TraceReferenceThinCounters(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    return trace_reference<true, false>(position, uv);
}
#endif
