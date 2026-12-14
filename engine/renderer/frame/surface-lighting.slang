module surface_lighting;

import frame.frame_data;
import frame.raster_surface;
import frame.atmosphere_view;
import materials.surface_eval;
import materials.pbr;
import materials.environment_lighting;
import emitters.lights;
import emitters.environment;
import shadows.local_shadow_maps;
import transport.ray_query;
import diagnostics.shadow_receiver;
import indirect.probe_grid;

#if defined(TAJS_EXTENDED_MATERIAL_BINDINGS) || defined(TAJS_DIRECT_MATERIAL_BINDINGS)
Texture2D<uint4> receiver_lights : register(t152);
#endif

// Unoccluded lighting has unit visibility and probe inspection bypasses
// direct light entirely. Neither needs a visibility attachment.
public float primary_visibility(int3 pixel, uint show_probe_diffuse)
{
    return analytic_lighting_enabled() && composable_shadows_enabled() && show_probe_diffuse == 0u ?
            pass_input.Load(pixel).r : 1.0;
}

bool next_receiver_light(inout LightIterator iterator, uint4 tile, inout uint slot, out uint row)
{
    const uint count = tile.x & 255u;
    if (count > 15u)
    {
        return next_light(iterator, row);
    }
    row = 0u;
    if (slot >= count)
    {
        return false;
    }
    ++slot;
    row = (tile[slot >> 2u] >> ((slot & 3u) * 8u)) & 255u;
    return true;
}

public struct LightingTargets
{
    public float4 lighting : SV_Target0;
#ifdef TAJS_SPECULAR_ONLY
    public float4 specular_response : SV_Target1;
    public float4 reflection_source : SV_Target2;
#else
    public float4 diffuse_source : SV_Target1;
    public float4 diffuse_response : SV_Target2;
#ifndef TAJS_DIFFUSE_ONLY
    public float4 specular_response : SV_Target3;
    public float4 reflection_source : SV_Target4;
#endif
#endif
};

float3 shade_analytic(Surface input, EvaluatedMaterial material, float3 geometric_normal, float3 view,
        float visibility, uint trace_local_shadows, uint filter_local_shadows, uint raster_local_shadows,
        bool selected, out float3 direct_diffuse)
{
    direct_diffuse = 0.0;
    if (!analytic_lighting_enabled())
        return 0.0;
    LightIterator iterator = light_iterator(input.world);
    const float3 primary_radiance = iterator.light_count > 0u ? scene_lights[0].radiance : float3(0.0);
    const float bias = world_ray_bias(input.world);
    const float ray_weight = shadow_ray_weight(input.world, trace_local_shadows);
    const bool primary_shadows = composable_shadows_enabled() && directional_shadows_enabled();
    const SurfaceLobes enabled = {direct_diffuse_enabled(), direct_specular_enabled(), transmission_enabled()};
    const bool can_transmit = pbr_can_transmit_direct(material.pbr, enabled);
    const bool primary_visible = can_transmit || dot(geometric_normal, direction_to_light.xyz) > 0.0;
    const float directional_visibility = primary_visible ? (primary_shadows ? visibility : 1.0) : 0.0;
    record_receiver_visibility(selected, 0u, !primary_visible ? 3u : primary_shadows ? 1u : 5u, directional_visibility);
    float3 primary_diffuse;
    float3 direct = pbr_composable_direct(material.pbr, geometric_normal, view, direction_to_light.xyz,
            enabled, primary_diffuse) * primary_radiance * directional_visibility;
    direct_diffuse = primary_diffuse * primary_radiance * directional_visibility;
    uint4 tile = uint4(255u, 0u, 0u, 0u);
#if defined(TAJS_EXTENDED_MATERIAL_BINDINGS) || defined(TAJS_DIRECT_MATERIAL_BINDINGS)
    if ((composable_controls & 32u) != 0u)
    {
        tile = receiver_lights.Load(int3(uint2(input.position.xy) / 8u, 0));
    }
#endif
    uint slot = 0u;
    uint index;
    [loop] while (next_receiver_light(iterator, tile, slot, index))
    {
        if (index == 0u)
        {
            continue;
        }
        const AnalyticLight light = scene_lights[index];
        float3 direction, incident;
        float distance;
        if (analytic_light_incident(light, input.world, direction, incident, distance))
        {
            const float side = dot(geometric_normal, direction) > 0.0 ? 1.0 : -1.0;
            if (side < 0.0 && !can_transmit)
            {
                record_receiver_visibility(selected, index, 3u, 0.0);
                continue;
            }
            float3 diffuse;
            const float3 response = pbr_composable_direct(material.pbr, geometric_normal, view, direction, enabled, diffuse);
            if (!any(response > 0.0))
            {
                continue;
            }
            float local_visibility = 1.0;
            if (light.shadows != 0u)
            {
                ShadowEvidence evidence = {};
                bool covered = false;
                bool missing = false;
                bool deferred = false;
                if (raster_local_shadows != 0u && ray_weight < 1.0)
                {
                    local_visibility = raster_local_visibility(light, input.world, side * geometric_normal, direction,
                            filter_local_shadows, covered, missing, evidence.region, deferred);
                    evidence.flags = 1u | (covered ? 2u : 0u) | (deferred ? 16u : 0u) | (missing ? 32u : 0u);
                }
                // A denied replacement cannot reuse stale depth or leak direct
                // light. Existing near-field rays need no extra fallback work.
                evidence.map_value = local_visibility;
                if (missing && ray_weight == 0.0)
                {
                    record_shadow_evidence(input.position.xy, index, evidence);
                    record_receiver_visibility(selected, index, 4u, 0.0);
                    continue;
                }
                // A light without atlas space still needs full visibility coverage.
                if (trace_local_shadows != 0u && (ray_weight > 0.0 || !covered))
                {
                    evidence.origin = shadow_ray_origin(input.world, geometric_normal, direction, bias);
                    evidence.direction = direction;
                    evidence.maximum = shadow_ray_maximum(distance, bias);
                    evidence.ray_weight = covered ? ray_weight : 1.0;
                    const bool occluded = ray_shadow_witness(evidence.origin, direction, evidence.maximum, evidence.caster);
                    evidence.flags |= 4u | (occluded ? 8u : 0u);
                    local_visibility = lerp(local_visibility, occluded ? 0.0 : 1.0, evidence.ray_weight);
                }
                record_shadow_evidence(input.position.xy, index, evidence);
            }
            record_receiver_visibility(selected, index, light.shadows != 0u ? 1u : 5u, local_visibility);
            if (local_visibility > 0.0)
            {
                direct += response * incident * local_visibility;
                direct_diffuse += diffuse * incident * local_visibility;
            }
        }
    }
    return direct;
}

public LightingTargets shade_surface(Surface input, EvaluatedMaterial material, float3 geometric_normal,
        float visibility, float openness, uint trace_local_shadows, uint filter_local_shadows,
        uint raster_local_shadows, uint show_probe_diffuse, bool screen_transmission)
{
    LightingTargets output = {};
    output.lighting.a = 1.0;
    const bool selected = select_shadow_receiver(input.position.xy, input.source_row, input.world);
#ifndef TAJS_SPECULAR_ONLY
    const bool capture_diffuse = (composable_controls & 128u) != 0u;
#endif
    const float3 view = surface_view_direction(input.world);
    // The interactive raster lighting uses the draft's thin-surface volume
    // approximation. Path transport retains the authored volume boundary.
    material.pbr.scatter_volume = false;
    if (material.pbr.unlit)
    {
        record_receiver_visibility(selected, 0xffffffffu, 2u, 0.0);
        if (show_probe_diffuse != 0u)
        {
            return output;
        }
        const float3 source = pbr_emission(material.pbr, material.emission, view);
        const float3 radiance = surface_emission_enabled() ? source : material.pbr.base_color;
        output.lighting.rgb = screen_transmission ? radiance : apply_surface_atmosphere(radiance, input.position.xy, input.world);
#ifndef TAJS_DIFFUSE_ONLY
        if (!screen_transmission && separate_reflection_source())
            output.reflection_source.rgb = apply_surface_atmosphere(source, input.position.xy, input.world);
#endif
#ifndef TAJS_SPECULAR_ONLY
        output.diffuse_source.rgb = capture_diffuse ? float3(0.0) : source;
#endif
        return output;
    }
    const bool diffuse_indirect = composable_diffuse_indirect_enabled();
    float3 diffuse_tint = 0.0;
    float environment_weight = 0.0;
    float3 front_diffuse = 0.0;
    if (diffuse_indirect || show_probe_diffuse != 0u)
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
#ifndef TAJS_SPECULAR_ONLY
        if (capture_diffuse)
        {
            output.diffuse_source.rgb = probe_diffuse;
        }
#endif
        front_diffuse = diffuse_tint * diffuse_baseline(material.normal, probes.value, probes.coverage, environment_weight);
    }
    const float3 ambient = material_environment(material.pbr, view, front_diffuse, screen_transmission);

    float3 direct_diffuse;
    const float3 direct = shade_analytic(input, material, geometric_normal, view, visibility, trace_local_shadows,
            filter_local_shadows, raster_local_shadows, selected, direct_diffuse);
    const float3 emission = pbr_emission(material.pbr, material.emission, view);
    const float3 scattered = ambient * material.ao + direct;
    const float3 radiance = surface_emission_enabled() ? scattered + emission : scattered;
    output.lighting.rgb = screen_transmission ? radiance : apply_surface_atmosphere(radiance, input.position.xy, input.world);
#ifndef TAJS_DIFFUSE_ONLY
    if (!screen_transmission && separate_reflection_source())
        output.reflection_source.rgb = apply_surface_atmosphere(scattered + emission, input.position.xy, input.world);
#endif
#ifndef TAJS_SPECULAR_ONLY
    // Exclude view-dependent highlights, the environment, haze and previous
    // bounces. The receiver's response also excludes specular and transmission.
    if (!capture_diffuse)
    {
        output.diffuse_source.rgb = direct_diffuse + emission;
    }
    output.diffuse_response.rgb = diffuse_tint * material.ao;
    output.diffuse_response.a = environment_weight;
#endif
#ifndef TAJS_DIFFUSE_ONLY
    output.specular_response.rgb = material_reflection_response(material.pbr, view) * material.ao;
#endif
    return output;
}
