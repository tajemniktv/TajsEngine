module surface_lighting;

import frame.frame_data;
#ifdef TAJS_CONNECTED_RELIEF
import materials.relief;
#endif
import frame.raster_surface;
import frame.atmosphere_view;
import materials.surface_eval;
import materials.pbr;
import materials.environment_lighting;
import emitters.lights;
import emitters.direct_sampling;
import emitters.environment;
import shadows.local_shadow_maps;
import shadows.local_shadow_rays;
import shadows.receiver_projection;
import transport.ray_query;
import diagnostics.shadow_receiver;
import indirect.probe_grid;

#ifdef TAJS_NO_LOCAL_SHADOW_RAYS
Texture2D<uint2> local_shadow_mask : register(t153);
#endif

// Unoccluded lighting has unit visibility and probe inspection bypasses
// direct light entirely. Neither needs a visibility attachment.
public float primary_visibility(int3 pixel, uint show_probe_diffuse)
{
    return analytic_lighting_enabled() && composable_shadows_enabled() && directional_shadows_enabled() && show_probe_diffuse == 0u ?
            pass_input.Load(pixel).r : 1.0;
}

public struct LightingTargets
{
    public float4 lighting : SV_Target0;
#ifdef TAJS_SPECULAR_ONLY
    public float4 specular_response : SV_Target1;
#ifdef TAJS_REFLECTION_SOURCE
    public float4 reflection_source : SV_Target2;
#endif
#else
    public float4 diffuse_source : SV_Target1;
    public float4 diffuse_response : SV_Target2;
#ifndef TAJS_DIFFUSE_ONLY
    public float4 specular_response : SV_Target3;
#ifdef TAJS_REFLECTION_SOURCE
    public float4 reflection_source : SV_Target4;
#endif
#endif
#endif
};

// Packed composable controls carry the isolated receiver view and light slot.
uint receiver_view() { return (composable_controls >> 19u) & 7u; }

#if defined(TAJS_CONNECTED_RELIEF) && !defined(TAJS_NO_LOCAL_SHADOW_RAYS)
bool blocked_connection(ReliefConnection relief, Surface input, float3 geometric, float3 direction, float distance)
{
    RayProxy proxy = {};
    if (relief_occluded(relief, input.uv, geometric, direction, distance, proxy.uv))
        return true;
    proxy.row = input.source_row;
    proxy.binding = relief.binding;
    proxy.normal = geometric;
    proxy.depth = abs(relief.scale) * relief.start;
    proxy.tolerance = 8.0 * world_ray_bias(relief.point, 1e-6);
    return ray_shadowed(relief.point, direction, world_ray_bias(relief.point), distance, proxy);
}
#endif

float3 shade_analytic(
#ifdef TAJS_CONNECTED_RELIEF
        ReliefConnection relief,
#endif
        Surface input, EvaluatedMaterial material, float3 geometric_normal, float3 view,
        float visibility, uint trace_local_shadows, uint filter_local_shadows, uint raster_local_shadows,
        bool selected, uint projection_source, SurfaceLobes camera, SurfaceLobes enabled,
        out float3 direct_diffuse, out float3 source_direct)
{
#ifdef TAJS_PROJECT_SHADOW_RECEIVER
    // Linked lighting owns either map comparison or inline ray traversal.
    // The local blocker mask projects in its own pass. Receiver diagnostics
    // use their separate combined shader and keep both providers.
#ifdef TAJS_NO_LOCAL_SHADOW_RAYS
    trace_local_shadows = 0u;
#else
    raster_local_shadows = 0u;
#endif
#endif
    direct_diffuse = source_direct = 0.0;
    if (!analytic_lighting_enabled())
        return 0.0;
    const bool shadow_view = receiver_view() == 5u;
    const uint shadow_slot = composable_controls >> 22u;
#ifdef TAJS_CONNECTED_RELIEF
    if (relief.binding != 0u)
        input.world = relief.point;
#endif
    DirectLightSampler samples = direct_light_sampler(input.world);
    const float3 primary_radiance = samples.rows.light_count > 0u ? scene_lights[0].radiance : float3(0.0);
    const float bias = world_ray_bias(input.world);
    const bool primary_shadows = composable_shadows_enabled() && directional_shadows_enabled();
    const bool can_transmit = pbr_can_transmit_direct(material.pbr, enabled);
    const bool primary_visible = can_transmit || dot(geometric_normal, direction_to_light.xyz) > 0.0;
    float directional_visibility = primary_visible ? (primary_shadows ? visibility : 1.0) : 0.0;
#if defined(TAJS_CONNECTED_RELIEF) && !defined(TAJS_NO_LOCAL_SHADOW_RAYS)
    if (primary_shadows && relief.binding != 0u && dot(geometric_normal, direction_to_light.xyz) > 1e-5)
        directional_visibility = blocked_connection(relief, input, geometric_normal, direction_to_light.xyz,
                unbounded_light_distance) ? 0.0 : 1.0;
#endif
    record_receiver_visibility(selected, 0u, !primary_visible ? 3u : primary_shadows ? 1u : 5u, directional_visibility);
    // Keep a single inlined BSDF for directional and local samples. Row zero
    // uses its own visibility product and is inert in local-only scenes.
    bool primary = any(primary_radiance != 0.0) && directional_visibility > 0.0;
    const bool additional = samples.rows.light_count > 1u;
    const uint4 tile = additional ? receiver_tile(input.position.xy) : uint4(0u);
    // Only the full linear list uses the scene row as its cursor.
    if (samples.rows.linear && (tile.x & 255u) > 15u)
        samples.rows.cursor = 1u;
    float3 direct = 0.0;
    ReceiverProjection projection = {};
    projection.source = projection_source;
    if (additional && (raster_local_shadows | trace_local_shadows) != 0u)
        locate_receiver(input.world, geometric_normal, projection);
    [loop] while (true)
    {
        AnalyticLightSample candidate = {};
        if (primary)
        {
            primary = false;
            candidate.direction = direction_to_light.xyz;
            candidate.incident = primary_radiance;
        }
        else
        {
            if (!additional)
                break;
            if (!next_direct_light(samples, candidate, false, false, tile))
                break;
        }
        const uint index = candidate.row;
        if (shadow_view && index != shadow_slot)
            continue;
        const AnalyticLight light = candidate.light;
        const float3 direction = candidate.direction;
        const float side = dot(geometric_normal, direction) > 0.0 ? 1.0 : -1.0;
        if (side < 0.0 && !can_transmit)
        {
            record_receiver_visibility(selected, index, 3u, 0.0);
            continue;
        }
        const SurfaceResponse lobes = pbr_composable_direct(material.pbr, geometric_normal, view, direction, enabled);
        const float3 response = lobes.total();
        const float3 diffuse = lobes.diffuse + lobes.transmission;
        if (index == 0u)
        {
            if (shadow_view)
                return float3(directional_visibility);
            direct = lobes.selected(camera) * candidate.incident * directional_visibility;
            source_direct = response * candidate.incident * directional_visibility;
            direct_diffuse = diffuse * candidate.incident * directional_visibility;
            continue;
        }
        if (!any(response > 0.0))
        {
            continue;
        }
        float local_visibility = 1.0;
        if (light.shadows != 0u)
        {
            ShadowEvidence evidence = {};
            bool deferred = false;
            if (raster_local_shadows != 0u)
            {
                local_visibility = raster_local_visibility(light, input.world, geometric_normal, direction,
                        side, filter_local_shadows, projection, evidence, deferred);
            }
            // Deferred slices suppress direct light until the dirty map is refreshed.
            evidence.map_value = local_visibility;
            if (deferred)
            {
                record_shadow_evidence(input.position.xy, index, evidence);
                record_receiver_visibility(selected, index, 4u, 0.0);
                continue;
            }
            if (trace_local_shadows != 0u)
            {
                evidence.ray_weight = 1.0;
#ifdef TAJS_NO_LOCAL_SHADOW_RAYS
                const bool occluded = any((local_shadow_mask.Load(int3(int2(input.position.xy), 0)) & local_shadow_bit(index)) != 0u);
#else
                bool occluded;
#ifdef TAJS_CONNECTED_RELIEF
                if (relief.binding != 0u && dot(geometric_normal, direction) > 1e-5)
                    occluded = blocked_connection(relief, input, geometric_normal, direction, candidate.distance);
                else
#endif
                    occluded = trace_local_blocker(input.world, geometric_normal, candidate, bias, evidence, projection);
#endif
                local_visibility = occluded ? 0.0 : 1.0;
            }
            record_shadow_evidence(input.position.xy, index, evidence);
        }
        record_receiver_visibility(selected, index, light.shadows != 0u ? 1u : 5u, local_visibility);
        if (shadow_view)
            return float3(local_visibility);
        if (local_visibility > 0.0)
        {
            direct += lobes.selected(camera) * candidate.incident * local_visibility;
            source_direct += response * candidate.incident * local_visibility;
            direct_diffuse += diffuse * candidate.incident * local_visibility;
        }
    }
    return direct;
}

public LightingTargets shade_surface(
#ifdef TAJS_CONNECTED_RELIEF
        ReliefConnection relief,
#endif
        Surface input, EvaluatedMaterial material, float3 geometric_normal,
        float visibility, float openness, uint trace_local_shadows, uint filter_local_shadows,
        uint raster_local_shadows, uint show_probe_diffuse, bool screen_transmission, uint projection_source = 0xffffffffu)
{
    LightingTargets output = {};
    output.lighting.a = 1.0;
    const bool selected = select_shadow_receiver(input.position.xy, input.source_row, input.world);
    const float3 view = surface_view_direction(input.world);
    // The interactive raster lighting uses the draft's thin-surface volume
    // approximation. Path transport retains the authored volume boundary.
    material.pbr.implicit_volume = false;
    if (material.pbr.unlit)
    {
        record_receiver_visibility(selected, 0xffffffffu, 2u, 0.0);
        if (show_probe_diffuse != 0u || receiver_view() != 0u)
        {
            return output;
        }
        const float3 source = pbr_emission(material.pbr, material.emission, view);
        const float3 radiance = surface_emission_enabled() ? source : material.pbr.base_color;
        output.lighting.rgb = screen_transmission ? radiance : apply_surface_atmosphere(radiance, input.position.xy, input.world);
#ifdef TAJS_REFLECTION_SOURCE
        if (!screen_transmission && separate_reflection_source())
            output.reflection_source.rgb = apply_surface_atmosphere(source, input.position.xy, input.world);
#endif
#ifndef TAJS_SPECULAR_ONLY
        output.diffuse_source.rgb = source;
#endif
        return output;
    }
    const bool reflection_source = !screen_transmission && separate_reflection_source();
    const bool diffuse_source = !screen_transmission && screen_diffuse_source_enabled();
    const bool diffuse_indirect = composable_diffuse_indirect_enabled();
    const SurfaceLobes camera = {direct_diffuse_enabled(), direct_specular_enabled(), transmission_enabled()};
    const SurfaceLobes incident = {camera.diffuse || reflection_source || diffuse_source,
            camera.specular || reflection_source, camera.transmission || reflection_source || diffuse_source};
    const SurfaceLobes ambient_camera = {diffuse_indirect, specular_indirect_enabled(), camera.transmission};
    const SurfaceLobes ambient_source = {diffuse_indirect || reflection_source,
            ambient_camera.specular, camera.transmission || reflection_source};
    float3 diffuse_tint = 0.0;
    float environment_weight = 0.0;
    float3 front_diffuse = 0.0;
    if (ambient_source.diffuse || show_probe_diffuse != 0u)
    {
        diffuse_tint = material_diffuse_tint(material.pbr, view);
        environment_weight = openness * environment_diffuse_weight(material.pbr);
        const ProbeIrradiance probes = probe_irradiance(input.world, geometric_normal);
        const float3 probe_diffuse = diffuse_tint * probes.value;
        if (show_probe_diffuse != 0u)
        {
            output.lighting.rgb = probe_diffuse;
            return output;
        }
        front_diffuse = diffuse_tint * diffuse_baseline(material.normal, probes.value, probes.coverage, environment_weight);
    }
    const SurfaceResponse environment = material_environment(material.pbr, view, front_diffuse, ambient_source, screen_transmission);
    const float3 ambient = environment.selected(ambient_camera);

    float3 direct_diffuse, source_direct;
    const float3 direct = shade_analytic(
#ifdef TAJS_CONNECTED_RELIEF
            relief,
#endif
            input, material, geometric_normal, view, visibility, trace_local_shadows,
            filter_local_shadows, raster_local_shadows, selected, projection_source, camera, incident, direct_diffuse, source_direct);
    if (receiver_view() != 0u)
    {
        output.lighting.rgb = direct + ambient * material.ao;
        return output;
    }
    const float3 emission = pbr_emission(material.pbr, material.emission, view);
    const float3 scattered = ambient * material.ao + direct;
    const float3 radiance = surface_emission_enabled() ? scattered + emission : scattered;
    output.lighting.rgb = screen_transmission ? radiance : apply_surface_atmosphere(radiance, input.position.xy, input.world);
#ifdef TAJS_REFLECTION_SOURCE
    if (reflection_source)
        output.reflection_source.rgb = apply_surface_atmosphere(source_direct + environment.total() * material.ao +
                emission, input.position.xy, input.world);
#endif
#ifndef TAJS_SPECULAR_ONLY
    // Exclude view-dependent highlights, the environment, haze and previous
    // bounces. The receiver's response also excludes specular and transmission.
    output.diffuse_source.rgb = direct_diffuse + emission;
    output.diffuse_response.rgb = diffuse_tint * material.ao;
    output.diffuse_response.a = environment_weight;
#endif
#ifndef TAJS_DIFFUSE_ONLY
    output.specular_response.rgb = material_reflection_response(material.pbr, view) * material.ao;
#endif
    return output;
}
