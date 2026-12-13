module environment_lighting;

import frame.frame_data;
import emitters.environment;
import materials.pbr;
import materials.fiber;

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
    if (material.hair)
    {
        return 0.0;
    }
    const float nv = saturate(dot(material.normal, view));
    float3 tint = material.base_color *((1.0 - material.metallic) *(1.0 - material.transmission) *(1.0 - material.diffuse_transmission) * pbr_diffuse_transmittance(
                    material, nv) *
           sheen_substrate_weight(material, nv) * coat_environment_weight(material, view));
    if (pbr_thin_scatter(material) > 0.0)
    {
        tint += pbr_scatter_albedo(material, false) * (pbr_diffuse_transmittance(material, nv) *
                sheen_substrate_weight(material, nv) * coat_environment_weight(material, view));
    }
    return tint;
}

// The reflection tracers follow the isotropic substrate's mirror direction.
// Coat, sheen, transmission and specialized directional lobes retain their
// own environment terms. The two coat crossings and sheen attenuate the
// replacement exactly as they attenuate the substrate in material_environment.
public float3 material_reflection_response(PbrSurface material, float3 view)
{
    const float nv = saturate(dot(material.normal, view));
    if (material.hair || material.anisotropy > 0.0 || material.retroreflection > 0.0 || nv <= 0.0)
    {
        return 0.0;
    }
    const float3 response = environment_controls.w != 0.0 ?
            pbr_surface_fresnel(material, nv) : pbr_environment_specular(material, nv);
    return response * (coat_environment_weight(material, view) * sheen_substrate_weight(material, nv));
}

public float3 reflection_environment(float3 direction, float roughness)
{
    return environment_controls.w != 0.0 ? filtered_environment(direction, roughness) :
            hemispherical_reflection(direction, roughness, float3(0.14, 0.13, 0.12),
                    float3(0.23, 0.28, 0.36)) * environment_controls.z;
}

public float3 material_environment_diffuse(PbrSurface material, float3 view)
{
    if (material.hair)
    {
        return 0.0;
    }
    const float3 tint = material_diffuse_tint(material, view);
    if (environment_controls.w != 0.0)
    {
        return environment_diffuse(material.normal) * tint;
    }
    return environment_radiance(material.normal) * tint * pbr_average_transmittance(material);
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
    material.scatter_volume = false;
    const float transmission = pbr_specular_transmission(material) *(1.0 - material.metallic);
    if (transmission <= 0.0 || (material.interface_ior == 0.0 && material.ior < 1.0))
    {
        return 0.0;
    }
    const float nv = saturate(dot(material.normal, view));
    const float interface_weight = pbr_surface_transmittance(material, nv);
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

public float3 material_environment(PbrSurface material, float3 view, bool diffuse_indirect = true, float diffuse_visibility = 1.0)
{
    if (material.hair)
    {
        const FiberContext context = pbr_fiber_context(material, view);
        const float roughness = max(material.fiber.beta_m, material.fiber.beta_n);
        float3 radiance = 0.0;
        // Interactive IBL approximates the anisotropic convolution by one
        // prefiltered lookup per resolved lobe plus a broad higher-order term.
        [unroll] for (uint lobe = 0u; lobe < fiber_lobe_count; ++lobe)
        {
            const float3 direction = pbr_surface_world(material, fiber_lobe_direction(context, lobe));
            const float3 incident = environment_controls.w != 0.0 ?
                    filtered_environment(direction, lobe == 3u ? 1.0 : roughness) :
                    environment_radiance(lobe == 3u ? float3(1.0, 0.0, 0.0) : direction);
            radiance += incident * context.attenuation[lobe];
        }
        return radiance;
    }
    material.scatter_volume = false;
    material.diffuse_transmission_color *= material_slab_attenuation(material, material.normal);
    float3 ambient;
    if (environment_controls.w == 0.0)
    {
        ambient = pbr_ambient_light(material, view, float3(0.14, 0.13, 0.12), float3(0.23, 0.28,
                        0.36), diffuse_indirect ? diffuse_visibility : 0.0) * environment_controls.z;
    }
    else
    {
        const float nv = saturate(dot(material.normal, view));
        const float nc = saturate(dot(material.coat_normal, view));
        const float coat_weight = coat_environment_weight(material, view);
        const float sheen_weight = sheen_substrate_weight(material, nv);
        const float3 reflectance_at_view = pbr_surface_fresnel(material, nv);
        float3 reflected = filtered_environment(pbr_environment_direction(material, view),
                material.roughness);
        if (material.retroreflection > 0.0)
        {
            reflected = lerp(reflected, filtered_environment(pbr_environment_direction(material,
                    pbr_retro_view(material.normal, view)), material.roughness), material.retroreflection);
        }
        const float back_weight =(1.0 - material.metallic) *(1.0 - material.transmission) *
                                  material.diffuse_transmission * pbr_diffuse_transmittance(material, nv);
        float3 back = material.diffuse_transmission_color * environment_diffuse(-material.normal) * back_weight;
        if (pbr_thin_scatter(material) > 0.0)
        {
            back += pbr_scatter_albedo(material, true) * environment_diffuse(-material.normal) *
                    pbr_diffuse_transmittance(material, nv);
        }
        ambient = (reflected * reflectance_at_view + back) * (coat_weight * sheen_weight);
        if (diffuse_indirect)
        {
            ambient += material_environment_diffuse(material, view) * diffuse_visibility;
        }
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
                       environment_diffuse(material.normal);
        }
    }
    return ambient + material_environment_transmission(material, view);
}
