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
import indirect.probe_grid;

public float3 shade_surface(Surface input, EvaluatedMaterial material, float3 geometric_normal,
        float visibility, float openness, uint trace_local_shadows, uint filter_local_shadows,
        uint raster_local_shadows, uint show_probe_diffuse, bool screen_transmission)
{
    const float3 view = surface_view_direction(input.world);
    // The interactive raster lighting uses the draft's thin-surface volume
    // approximation. Path transport retains the authored volume boundary.
    material.pbr.scatter_volume = false;
    if (material.pbr.unlit)
    {
        if (show_probe_diffuse != 0u)
        {
            return 0.0;
        }
        const float3 radiance = material.base_color + (material.pbr.unlit_add_emission ? material.emission : float3(0.0));
        return screen_transmission ? radiance : apply_surface_atmosphere(radiance, input.position.xy, input.world);
    }
    const bool diffuse_indirect = composable_diffuse_indirect_enabled();
    float3 ambient = material_environment(material.pbr, view, diffuse_indirect);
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
            return probe_diffuse;
        }
        if (probes.coverage > 0.0)
        {
            ambient = max(0.0, ambient - material_environment_diffuse(material.pbr,
                            view) * probes.coverage) + probe_diffuse;
        }
    }

    LightIterator iterator = light_iterator(input.world);
    const float3 primary_radiance = iterator.light_count > 0u ? scene_lights[0].radiance : float3(0.0);
    const float bias = world_ray_bias(input.world);
    const bool primary_shadows = composable_shadows_enabled() && directional_shadows_enabled();
    const bool can_transmit = material.pbr.hair || material.pbr.diffuse_transmission > 0.0 ||
            any(pbr_scatter_albedo(material.pbr, true) > 0.0);
    const bool primary_visible = can_transmit || dot(geometric_normal, direction_to_light.xyz) > 0.0;
    const float directional_visibility = primary_visible ? (primary_shadows ? visibility : 1.0) : 0.0;
    const float3 primary_filter = dot(material.normal, direction_to_light.xyz) < 0.0 ?
    material_slab_attenuation(material.pbr, direction_to_light.xyz) : float3(1.0);
    float3 direct = pbr_evaluate(material.pbr, view,
            direction_to_light.xyz) * primary_radiance * directional_visibility * primary_filter;
    uint index;
    [loop] while (next_light(iterator, index))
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
                continue;
            }
            const float3 response = pbr_evaluate(material.pbr, view, direction);
            if (!any(response > 0.0))
            {
                continue;
            }
            const bool occluded = trace_local_shadows != 0u && light.shadows != 0u &&
            ray_shadowed(input.world +(side * geometric_normal + direction) * bias,
                    direction, 0.0, max(0.0, distance - 2.0 * bias));
            if (!occluded)
            {
                const float local_visibility = raster_local_shadows != 0u ?
                raster_local_visibility(light, input.world, side * geometric_normal,
                        filter_local_shadows) : 1.0;
                const float3 slab_filter = side < 0.0 ? material_slab_attenuation(material.pbr,
                        direction) : float3(1.0);
                direct += response * incident * local_visibility * slab_filter;
            }
        }
    }
    const float emission_weight = pbr_coat_transmittance(material.pbr.coat, dot(
                    material.pbr.coat_normal, view));
    const float3 radiance = ambient * (material.ao * openness) + direct + material.emission * emission_weight;
    return screen_transmission ? radiance : apply_surface_atmosphere(radiance, input.position.xy, input.world);
}
