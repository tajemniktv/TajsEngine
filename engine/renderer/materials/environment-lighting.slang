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
    const float nv = saturate(dot(material.normal, view));
    if (material.hair || nv <= 0.0)
    {
        return 0.0;
    }
    material.implicit_volume = false;
    float3 tint = material.base_color * ((1.0 - material.metallic) *
            (1.0 - material.transmission) * (1.0 - material.diffuse_transmission));
    if (pbr_thin_scatter(material) > 0.0)
    {
        tint += pbr_scatter_albedo(material, false);
    }
    return tint * (pbr_diffuse_transmittance(material, nv) *
            sheen_substrate_weight(material, nv) * coat_environment_weight(material, view));
}

// The environment supplies filtered incident radiance. Apply the same
// integrated single-scattering response to every source and tracer replacement.
float3 pbr_environment_specular(float4 reflectance, float nv, float roughness, float anisotropy = 0.0)
{
    uint width, height;
    environment_ggx.GetDimensions(width, height);
    const float2 size = float2(width, height);
    const float2 uv = float2(sqrt(saturate(nv)), clamp(roughness, pbr_min_roughness, 1.0));
    float2 weights = environment_ggx.SampleLevel(environment_sampler,
        (uv * (size - 1.0) + 0.5) / size, 0).rg;
    if (anisotropy > 0.0)
    {
        // Normal incidence is azimuth-independent. At oblique angles a
        // full integral also depends on tangent azimuth. Approximate the
        // correction by fading with projected view area to preserve the
        // isotropic grazing limit and avoid negative Schlick terms.
        const float2 point = float2(saturate(anisotropy), uv.y);
        const float2 delta = environment_ggx.SampleLevel(environment_sampler,
            (point * (size - 1.0) + 0.5) / size, 0).ba;
        weights = max(0.0, weights + saturate(nv) * delta);
    }
    return reflectance.rgb * weights.x + reflectance.a * weights.y;
}
float3 pbr_environment_specular(PbrSurface surface, float nv)
{
    float4 reflectance = pbr_reflectance(surface);
    if (surface.iridescence > 0.0 && surface.iridescence_thickness_nm > 0.0)
    {
        const float weight = pbr_schlick_weight(nv);
        const float3 film = pbr_surface_fresnel(surface, reflectance, nv);
        reflectance.rgb = saturate((film - reflectance.a * weight) / max(1.0 - weight, 1.0e-5));
    }
    return pbr_environment_specular(reflectance, nv, surface.roughness, surface.anisotropy);
}

public float environment_diffuse_weight(PbrSurface material)
{
    if (!environment_lighting_enabled())
        return 0.0;
    return pbr_average_transmittance(material);
}

// The reflection tracers follow the isotropic substrate's mirror direction.
// Coat, sheen, transmission and specialized directional lobes retain their
// own environment terms. The two coat crossings and sheen attenuate the
// replacement exactly as they attenuate the substrate in material_environment.
public float3 material_reflection_response(PbrSurface material, float3 view)
{
    const float nv = saturate(dot(material.normal, view));
    if (!specular_indirect_enabled() || material.hair || material.anisotropy > 0.0 || material.retroreflection > 0.0 || nv <= 0.0)
    {
        return 0.0;
    }
    return pbr_environment_specular(material, nv) * (coat_environment_weight(material, view) * sheen_substrate_weight(material, nv));
}

public float3 reflection_environment(float3 direction, float roughness)
{
    if (!environment_lighting_enabled())
        return 0.0;
    return environment_controls.w != 0.0 ? filtered_environment(direction, roughness) :
            hemisphere_radiance(direction, pbr_roughness_alpha(roughness));
}

// World irradiance already includes probe coverage. Only the uncovered
// fraction can use environment visibility. Lighting and screen replacement
// must evaluate the same baseline before applying the receiver tint.
public float3 diffuse_baseline(float3 normal, float3 world, float coverage, float environment_weight)
{
    const float residual = (1.0 - coverage) * environment_weight;
    return residual > 0.0 ? world + environment_diffuse(normal) * residual : world;
}

// A slab lookup has a known direction. Both coat crossings and the sheen
// allocation must follow it, even when the incident radiance is prefiltered.
public float3 material_slab_transmission(PbrSurface material, float3 view, out float3 direction)
{
    direction = -view;
    // The glTF compatibility value zero is a reflection convention, not an optical ratio.
    if (material.transmission <= 0.0 || material.metallic >= 1.0 ||
            (material.interface_ior == 0.0 && material.ior < 1.0))
        return 0.0;
    if (material.slab_thickness_m > 0.0)
    {
        direction = refract(-view, material.normal, 1.0 / material.ior);
        if (!any(direction != 0.0))
            return 0.0;
    }
    material.implicit_volume = false;
    const float nv = saturate(dot(material.normal, view));
    const float3 tint = material.slab_thickness_m > 0.0 ?
            material_slab_attenuation(material, direction) : material.base_color;
    return tint * pbr_specular_transmission(material) * (1.0 - material.metallic) *
            pbr_specular_transmittance(material, nv) * pbr_substrate_transmittance(material, view, direction);
}

float3 material_environment_transmission(PbrSurface material, float3 view)
{
    float3 direction;
    const float3 weight = material_slab_transmission(material, view, direction);
    if (!any(weight > 0.0))
        return 0.0;
    const float3 radiance = environment_controls.w != 0.0 ? filtered_environment(direction,
            material.roughness)
    : environment_radiance(direction);
    return radiance * weight;
}

// Front diffuse is resolved by the caller. A refractive view layer owns
// transmission exclusively, so its environment approximation is omitted.
public float3 material_environment(PbrSurface material, float3 view, float3 front_diffuse,
        bool screen_transmission = false, bool secondary = false)
{
    // A disabled environment leaves valid world and screen estimates intact.
    if (!environment_lighting_enabled())
        return front_diffuse;
    const bool specular = secondary || specular_indirect_enabled();
    const bool transmit = secondary || transmission_enabled();
    if (material.hair)
    {
        if (!specular)
            return 0.0;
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
    material.implicit_volume = false;
    const float nv = saturate(dot(material.normal, view));
    const float nc = saturate(dot(material.coat_normal, view));
    const float coat_weight = coat_environment_weight(material, view);
    float3 ambient = front_diffuse;
    if (nv > 0.0)
    {
        const float substrate_weight = coat_weight * sheen_substrate_weight(material, nv);
        if (specular)
        {
            float3 reflected = reflection_environment(pbr_environment_direction(material, view), material.roughness);
            if (material.retroreflection > 0.0)
            {
                reflected = lerp(reflected, reflection_environment(pbr_environment_direction(material,
                        pbr_retro_view(material.normal, view)), material.roughness), material.retroreflection);
            }
            ambient += reflected * pbr_environment_specular(material, nv) * substrate_weight;
            if (pbr_max_component(material.sheen_color) > 0.0)
                ambient += coat_weight * material.sheen_color * pbr_sheen_albedo(nv,
                        material.sheen_roughness) * environment_diffuse(material.normal);
        }
        if (transmit)
        {
            float3 back = material.diffuse_transmission_color * ((1.0 - material.metallic) *
                    (1.0 - material.transmission) * material.diffuse_transmission);
            if (any(back > 0.0))
                back *= material_slab_attenuation(material, material.normal);
            if (pbr_thin_scatter(material) > 0.0)
                back += pbr_scatter_albedo(material, true);
            if (any(back > 0.0))
                ambient += back * environment_diffuse(-material.normal) * (pbr_diffuse_transmittance(material, nv) *
                        environment_diffuse_weight(material) * substrate_weight);
        }
    }
    if (specular && material.coat > 0.0 && nc > 0.0)
    {
        const float3 coat_radiance = reflection_environment(reflect(-view, material.coat_normal), material.coat_roughness);
        ambient += material.coat * coat_radiance * pbr_environment_specular(float4(float3(pbr_dielectric_f0), 1.0),
                nc, material.coat_roughness);
    }
    if (transmit && !screen_transmission)
        ambient += material_environment_transmission(material, view);
    return ambient;
}
