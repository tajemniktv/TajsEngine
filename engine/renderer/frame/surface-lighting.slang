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

// Only export active material responses. A specular-only request needs
// two contiguous attachments, including the base lighting target.
public struct LightingTargets
{
    public float4 lighting : SV_Target0;
#ifdef TAJS_SPECULAR_ONLY
    public float4 specular_response : SV_Target1;
#else
    public float4 diffuse_source : SV_Target1;
    public float4 diffuse_response : SV_Target2;
#ifndef TAJS_DIFFUSE_ONLY
    public float4 specular_response : SV_Target3;
#endif
#endif
};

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
        const float3 radiance = material.base_color + (material.pbr.unlit_add_emission ? material.emission : float3(0.0));
        output.lighting.rgb = screen_transmission ? radiance : apply_surface_atmosphere(radiance, input.position.xy, input.world);
#ifndef TAJS_SPECULAR_ONLY
        output.diffuse_source.rgb = capture_diffuse ? float3(0.0) : radiance;
#endif
        return output;
    }
    const bool diffuse_indirect = composable_diffuse_indirect_enabled();
    // AO estimates front-side diffuse environment visibility. Reflections,
    // transmission and independently gathered indirect light own their visibility.
    float3 ambient = material_environment(material.pbr, view, diffuse_indirect, openness);
    if (screen_transmission)
    {
        ambient = max(0.0, ambient - material_environment_transmission(material.pbr, view));
    }
    if (diffuse_indirect || show_probe_diffuse != 0u)
    {
        const ProbeIrradiance probes = probe_irradiance(input.world, geometric_normal);
        const float3 probe_diffuse = material_diffuse_tint(material.pbr, view) * probes.value;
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
        if (probes.coverage > 0.0)
        {
            ambient = max(0.0, ambient - material_environment_diffuse(material.pbr,
                            view) * (probes.coverage * openness)) + probe_diffuse;
        }
    }

    LightIterator iterator = light_iterator(input.world);
    const float3 primary_radiance = iterator.light_count > 0u ? scene_lights[0].radiance : float3(0.0);
    const float bias = world_ray_bias(input.world);
    const float ray_weight = shadow_ray_weight(input.world, trace_local_shadows);
    const bool primary_shadows = composable_shadows_enabled() && directional_shadows_enabled();
    const bool can_transmit = material.pbr.hair || material.pbr.diffuse_transmission > 0.0 ||
            any(pbr_scatter_albedo(material.pbr, true) > 0.0);
    const bool primary_visible = can_transmit || dot(geometric_normal, direction_to_light.xyz) > 0.0;
    const float directional_visibility = primary_visible ? (primary_shadows ? visibility : 1.0) : 0.0;
    record_receiver_visibility(selected, 0u, !primary_visible ? 3u : primary_shadows ? 1u : 5u, directional_visibility);
    const float3 primary_filter = dot(material.normal, direction_to_light.xyz) < 0.0 ?
    material_slab_attenuation(material.pbr, direction_to_light.xyz) : float3(1.0);
    float3 primary_diffuse;
    float3 direct = pbr_evaluate(material.pbr, view, direction_to_light.xyz,
            primary_diffuse) * primary_radiance * directional_visibility * primary_filter;
    float3 direct_diffuse = primary_diffuse * primary_radiance * directional_visibility * primary_filter;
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
        float3 direction = light.direction;
        float3 incident = light.radiance;
        float distance = 3.402823e38;
        if (light.kind == 0u || local_light_incident(light, input.world, direction, incident, distance))
        {
            const float side = dot(geometric_normal, direction) > 0.0 ? 1.0 : -1.0;
            if (side < 0.0 && !can_transmit)
            {
                record_receiver_visibility(selected, index, 3u, 0.0);
                continue;
            }
            float3 diffuse;
            const float3 response = pbr_evaluate(material.pbr, view, direction, diffuse);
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
                    local_visibility = raster_local_visibility(light, input.world, side * geometric_normal,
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
                    evidence.origin = input.world + (side * geometric_normal + direction) * bias;
                    evidence.direction = direction;
                    evidence.maximum = max(0.0, distance - 2.0 * bias);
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
                const float3 slab_filter = side < 0.0 ? material_slab_attenuation(material.pbr,
                        direction) : float3(1.0);
                direct += response * incident * local_visibility * slab_filter;
                direct_diffuse += diffuse * incident * local_visibility * slab_filter;
            }
        }
    }
    const float emission_weight = pbr_coat_transmittance(material.pbr.coat, dot(
                    material.pbr.coat_normal, view));
    const float3 radiance = ambient * material.ao + direct + material.emission * emission_weight;
    output.lighting.rgb = screen_transmission ? radiance : apply_surface_atmosphere(radiance, input.position.xy, input.world);
#ifndef TAJS_SPECULAR_ONLY
    // Exclude view-dependent highlights, the environment, haze and previous
    // bounces. The receiver's response also excludes specular and transmission.
    if (!capture_diffuse)
    {
        output.diffuse_source.rgb = direct_diffuse + material.emission * emission_weight;
    }
    output.diffuse_response.rgb = material_diffuse_tint(material.pbr, view) * material.ao;
    output.diffuse_response.a = openness * (environment_controls.w == 0.0 ? pbr_average_transmittance(material.pbr) : 1.0);
#endif
#ifndef TAJS_DIFFUSE_ONLY
    output.specular_response.rgb = material_reflection_response(material.pbr, view) * material.ao;
#endif
    return output;
}
