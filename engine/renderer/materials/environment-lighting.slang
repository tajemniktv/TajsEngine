module environment_lighting;

import frame.frame_data;
import emitters.environment;
import materials.pbr;

float coat_environment_weight(PbrSurface material, float3 view)
{
    const float average_fresnel = pbr_dielectric_f0 +(1.0 - pbr_dielectric_f0) / 21.0;
    return pbr_coat_transmittance(material.coat, dot(material.coat_normal,
                    view)) *(1.0 - material.coat * average_fresnel);
}

float sheen_substrate_weight(PbrSurface material, float nv)
{
    const float strength = pbr_max_component(material.sheen_color);
    return strength > 0.0 ? 1.0 - strength * pbr_sheen_albedo(nv, material.sheen_roughness) : 1.0;
}

public float3 material_diffuse_tint(PbrSurface material, float3 view)
{
    const float nv = saturate(dot(material.normal, view));
    return material.base_color *((1.0 - material.metallic) *(1.0 - material.transmission) *(1.0 - material.diffuse_transmission) * pbr_dielectric_transmittance(
                    pbr_dielectric(material), nv) *
           sheen_substrate_weight(material, nv) * coat_environment_weight(material, view));
}

public float3 material_environment_diffuse(PbrSurface material, float3 view)
{
    const float3 tint = material_diffuse_tint(material, view);
    if (environment_controls.w != 0.0)
    {
        return filtered_environment(material.normal, 0.85) * tint;
    }
    return environment_radiance(material.normal) * tint * pbr_dielectric_average_transmittance(
            pbr_dielectric(material));
}

public float3 material_slab_attenuation(PbrSurface material, float3 direction)
{
    if (material.thickness_m <= 0.0 || material.attenuation_distance_m == 0.0)
    {
        return 1.0;
    }
    const float slab_distance = material.thickness_m / max(0.001, abs(dot(material.normal,
                            direction)));
    return pow(max(0.0, material.attenuation_color),
            slab_distance / material.attenuation_distance_m);
}

public float3 material_environment_transmission(PbrSurface material, float3 view)
{
    const float transmission = material.transmission *(1.0 - material.metallic);
    if (transmission <= 0.0 || material.ior < 1.0)
    {
        return 0.0;
    }
    const float nv = saturate(dot(material.normal, view));
    const float interface_weight = pbr_dielectric_transmittance(pbr_dielectric(material), nv);
    // The raster preview samples the environment through an approximate slab. Reference
    // transport traces scene refraction and measures the segment length in world meters.
    float3 direction = -view;
    float3 attenuation = material.base_color;
    if (material.thickness_m > 0.0)
    {
        direction = refract(-view, material.normal, 1.0 / material.ior);
        attenuation = material_slab_attenuation(material, direction);
    }
    const float3 radiance = environment_controls.w != 0.0 ? filtered_environment(direction,
            material.roughness)
    : environment_radiance(direction);
    return radiance * attenuation *(transmission * interface_weight *
                                     coat_environment_weight(material,
                    view) * sheen_substrate_weight(material, nv));
}

public float3 material_environment(PbrSurface material, float3 view)
{
    material.diffuse_transmission_color *= material_slab_attenuation(material, material.normal);
    float3 ambient;
    if (environment_controls.w == 0.0)
    {
        ambient = pbr_ambient_light(material, view, float3(0.14, 0.13, 0.12), float3(0.23, 0.28,
                        0.36));
    }
    else
    {
        const float nv = saturate(dot(material.normal, view));
        const float nc = saturate(dot(material.coat_normal, view));
        const float coat_weight = coat_environment_weight(material, view);
        const float sheen_weight = sheen_substrate_weight(material, nv);
        const float4 reflectance = pbr_reflectance(material);
        const float3 reflectance_at_view = pbr_fresnel(reflectance, nv);
        const float3 reflected = filtered_environment(reflect(-view, material.normal),
                material.roughness);
        const float back_weight =(1.0 - material.metallic) *(1.0 - material.transmission) *
                                  material.diffuse_transmission * pbr_dielectric_transmittance(
                pbr_dielectric(material), nv);
        const float3 back = material.diffuse_transmission_color * filtered_environment(
                -material.normal, 0.85) * back_weight;
        ambient = material_environment_diffuse(material,
                view) +(reflected * reflectance_at_view + back) *(coat_weight * sheen_weight);
        if (material.coat > 0.0)
        {
            const float3 coat_radiance = filtered_environment(reflect(-view, material.coat_normal),
                    material.coat_roughness);
            ambient += material.coat * coat_radiance * pbr_environment_specular(float4(float3(
                                    pbr_dielectric_f0), 1.0),
                    nc, material.coat_roughness);
        }
        if (pbr_max_component(material.sheen_color) > 0.0)
        {
            ambient += coat_weight * material.sheen_color * pbr_sheen_albedo(nv,
                    material.sheen_roughness) *
                       filtered_environment(material.normal, 0.85);
        }
    }
    return ambient + material_environment_transmission(material, view);
}
