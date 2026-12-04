import frame.frame_data;
import frame.raster_surface;
import materials.surface_eval;
import materials.pbr;
import emitters.lights;
import emitters.environment;
import shadows.local_shadow_maps;
import transport.ray_query;
import indirect.probe_grid;

Texture2D<float4> ambient_occlusion : register(t1);

cbuffer LightingOptions : register(b1) {
    uint use_ambient_occlusion;
    uint trace_local_shadows;
    uint filter_local_shadows;
    uint raster_local_shadows;
    uint show_probe_diffuse;
};

Surface ViewVertex(Vertex input) {
    return instance_surface(input);
}

float4 Shade(Surface input, bool front_face : SV_IsFrontFace) : SV_Target {
    require_coverage(input, front_face);
    const int3 pixel = int3(int2(input.position.xy), 0);
    const EvaluatedMaterial material = evaluate_material(input, front_face);
    const float3 view = normalize(camera_position.xyz - input.world);
    float3 ambient = pbr_ambient_light(material.base_color, material.roughness, material.metallic,
                                            material.normal, view, float3(0.14, 0.13, 0.12), float3(0.23, 0.28, 0.36));

    const float nv = saturate(dot(material.normal, view));
    const float3 diffuse_tint = material.base_color * (1.0 - material.metallic) *
                                pbr_dielectric_transmittance(nv);
    const float3 approximate_sky = lerp(float3(0.14, 0.13, 0.12), float3(0.23, 0.28, 0.36),
                                        saturate(0.5 + 0.5 * material.normal.y));
    float3 ambient_diffuse = diffuse_tint * approximate_sky * ((1.0 - pbr_dielectric_f0) * (20.0 / 21.0));
    if (environment_controls.w != 0.0) {
        ambient_diffuse = diffuse_tint * filtered_environment(material.normal, 0.85);
        const float3 reflectance = lerp(pbr_normal_reflectance(material.base_color, material.metallic),
                                        float3(1.0), pbr_schlick_weight(nv));
        const float3 specular = filtered_environment(reflect(-view, material.normal), material.roughness) * reflectance;
        ambient = ambient_diffuse + specular;
    }

    const float3 probe_diffuse = diffuse_tint * probe_irradiance(input.world, material_geometric_normal(input, front_face));
    if (show_probe_diffuse != 0u) {
        return float4(probe_diffuse, 1.0);
    }
    if (probe_dimensions.w != 0u) {
        ambient = max(0.0, ambient - ambient_diffuse) + probe_diffuse;
    }

    const float visibility = pass_input.Load(pixel).r;
    const float openness = use_ambient_occlusion != 0 ? ambient_occlusion.Load(pixel).r : 1.0;
    uint count, stride;
    scene_lights.GetDimensions(count, stride);
    const float3 sun_radiance = count > 0 ? scene_lights[0].radiance : float3(0.0);
    float3 direct = pbr_direct_light(material.base_color, material.roughness, material.metallic,
                                    material.normal, view, direction_to_light.xyz) * (sun_radiance * visibility);
    const float3 geometric_normal = material_geometric_normal(input, front_face);
    const float bias = world_ray_bias(input.world);
    [loop] for (uint index = 1; index < count; ++index) {
        const AnalyticLight light = scene_lights[index];
        float3 direction, incident;
        float distance;
        if (local_light_incident(light, input.world, direction, incident, distance) &&
            dot(material.normal, direction) > 0) {
            const bool occluded = trace_local_shadows != 0u && light.shadows != 0u &&
                ray_occluded(input.world + (geometric_normal + direction) * bias,
                             direction, 0.0, max(0.0, distance - 2.0 * bias), true);
            if (!occluded) {
                const float local_visibility = raster_local_shadows != 0u ?
                    raster_local_visibility(light, input.world, geometric_normal, filter_local_shadows) : 1.0;
                direct += pbr_direct_light(material.base_color, material.roughness, material.metallic,
                                           material.normal, view, direction) * (incident * local_visibility);
            }
        }
    }
    return float4(ambient * (material.ao * openness) + direct + material.emission, 1);
}
