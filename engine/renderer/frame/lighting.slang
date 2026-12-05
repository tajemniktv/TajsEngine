import frame.frame_data;
import frame.raster_surface;
import materials.surface_eval;
import materials.pbr;
import materials.environment_lighting;
import emitters.lights;
import emitters.environment;
import shadows.local_shadow_maps;
import transport.ray_query;
import indirect.probe_grid;

Texture2D<float4> ambient_occlusion : register(t1);

cbuffer LightingOptions : register(b1)
{
    uint use_ambient_occlusion;
    uint trace_local_shadows;
    uint filter_local_shadows;
    uint raster_local_shadows;
    uint show_probe_diffuse;
};

Surface ViewVertex(Vertex input)
{
    return instance_surface(input);
}

float4 Shade(Surface input, bool front_face : SV_IsFrontFace) : SV_Target
{
    require_coverage(input, front_face);
    const int3 pixel = int3(int2(input.position.xy), 0);
    const EvaluatedMaterial material = evaluate_material(input, front_face);
    const float3 view = normalize(camera_position.xyz - input.world);
    if (material.pbr.unlit)
    {
        return float4(show_probe_diffuse != 0u ? float3(0.0) : material.base_color, 1.0);
    }
    float3 ambient = material_environment(material.pbr, view);
    const float3 geometric_normal = material_geometric_normal(input, front_face);
    const float3 probe_diffuse = material_diffuse_tint(material.pbr, view) * probe_irradiance(
            input.world, geometric_normal);
    if (show_probe_diffuse != 0u)
    {
        return float4(probe_diffuse, 1.0);
    }
    if (probe_dimensions.w != 0u)
    {
        ambient = max(0.0, ambient - material_environment_diffuse(material.pbr,
                        view)) + probe_diffuse;
    }

    const float visibility = pass_input.Load(pixel).r;
    const float openness = use_ambient_occlusion != 0 ? ambient_occlusion.Load(pixel).r : 1.0;
    uint count, stride;
    scene_lights.GetDimensions(count, stride);
    const float3 sun_radiance = count > 0 ? scene_lights[0].radiance : float3(0.0);
    const float bias = world_ray_bias(input.world);
    float directional_visibility = visibility;
    if (material.pbr.diffuse_transmission > 0.0 && dot(geometric_normal,
                    direction_to_light.xyz) < 0.0)
    {
        directional_visibility = trace_local_shadows == 0u ||
        !ray_shadowed(input.world +(direction_to_light.xyz - geometric_normal) * bias,
                direction_to_light.xyz, 0.0, 3.402823e38) ? 1.0 : 0.0;
    }
    const float3 sun_filter = dot(material.normal, direction_to_light.xyz) < 0.0 ?
    material_slab_attenuation(material.pbr, direction_to_light.xyz) : float3(1.0);
    float3 direct = pbr_evaluate(material.pbr, view,
            direction_to_light.xyz) * sun_radiance * directional_visibility * sun_filter;
    [loop] for (uint index = 1; index < count; ++index)
    {
        const AnalyticLight light = scene_lights[index];
        float3 direction, incident;
        float distance;
        if (local_light_incident(light, input.world, direction, incident, distance))
        {
            const float side = dot(geometric_normal, direction) > 0.0 ? 1.0 : -1.0;
            if (side < 0.0 && material.pbr.diffuse_transmission <= 0.0)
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
    return float4(ambient *(material.ao * openness) + direct + material.emission * emission_weight,
            1);
}
