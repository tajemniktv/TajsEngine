module path_dielectric;

import materials.pbr;
import materials.thin_film;

// Adapted from TajsGodot's standard_dielectric_inc.glsl and
// standard_brdf_inc.glsl. The closed-boundary formulas use radiance transport.
public struct PathInterface
{
    public float from_ior;
    public float to_ior;
    public float material_ior;
    public bool thin;
};

public struct PathInterfaceEvaluation
{
    public float3 scattering;
    public float density;
};

float path_max_channel(float3 value)
{
    return max(value.x, max(value.y, value.z));
}

public bool path_interface_delta(PathInterface boundary, PbrSurface material)
{
    return boundary.from_ior == boundary.to_ior || (material.interface_ior > 0.0 && material.roughness == 0.0);
}

public float3 path_boundary_fresnel(PathInterface boundary, PbrSurface material, float cosine)
{
    const float4 dielectric = pbr_dielectric(material);
    if (boundary.from_ior == boundary.to_ior)
    {
        return 0.0;
    }
    const float from_scaled = boundary.from_ior / max(boundary.from_ior, boundary.to_ior);
    const float to_scaled = boundary.to_ior / max(boundary.from_ior, boundary.to_ior);
    const float sin_theta = sqrt(max(0.0,(1.0 - cosine) *(1.0 + cosine)));
    const float sin_transmitted = sin_theta == 0.0 ? 0.0 :(from_scaled / to_scaled) * sin_theta;
    if (sin_transmitted >= 1.0)
    {
        return 1.0; // No transmission at total internal reflection.
    }
    const float cos_transmitted = sqrt(max(0.0, 1.0 - sin_transmitted * sin_transmitted));
    const float s =(from_scaled * cosine - to_scaled * cos_transmitted) /
    max(from_scaled * cosine + to_scaled * cos_transmitted, 1e-20);
    const float p =(to_scaled * cosine - from_scaled * cos_transmitted) /
    max(to_scaled * cosine + from_scaled * cos_transmitted, 1e-20);
    const float physical = 0.5 *(s * s + p * p);
    const float interface_ratio =(from_scaled - to_scaled) /(from_scaled + to_scaled);
    const float interface_f0 = interface_ratio * interface_ratio;
    const float material_ratio =(boundary.material_ior - 1.0) /(boundary.material_ior + 1.0);
    const float material_f0 = material_ratio * material_ratio;
    const float grazing = material_f0 > 0.0 ? dielectric.a : 1.0;
    const float3 f0 = material_f0 > 0.0 ? dielectric.rgb *(interface_f0 / material_f0) : float3(
            interface_f0);
    const float angular = saturate((physical - interface_f0) / max(1.0 - interface_f0, 1e-20));
    const float3 base = lerp(clamp(f0, 0.0, grazing), float3(grazing), angular);
    const float3 reflected = material.iridescence > 0.0 && material.iridescence_thickness_nm > 0.0 ?
            lerp(base, thin_film_fresnel(dielectric.rgb, material.iridescence_ior,
                    material.iridescence_thickness_nm, cosine), material.iridescence) : base;
    // A PBRT thin sheet includes all internal reflections between its two
    // coincident interfaces: R + (1-R)^2 R / (1-R^2) = 2R/(1+R).
    return material.interface_ior > 0.0 && material.interface_thin ?
            (2.0 * reflected) / (1.0 + reflected) : reflected;
}

public bool path_transmit_interface(PathInterface boundary, PbrSurface material,
        float3 view,
        float3 half_vector, float event, out float3 direction)
{
    const float3 normal = material.normal;
    const float probability = path_max_channel(path_boundary_fresnel(boundary, material,
                    saturate(dot(view, half_vector))));
    if (event >= probability)
    {
        direction = boundary.thin ? reflect(reflect(-view, half_vector), normal)
        : refract(-view, half_vector, boundary.from_ior / boundary.to_ior);
        return true;
    }
    direction = reflect(-view, half_vector);
    if (material.retroreflection > 0.0 && event < probability * material.retroreflection)
    {
        direction = pbr_retro_view(normal, direction);
    }
    return false;
}

// Evaluate the microfacet event with its solid-angle density. Reflection and
// thin transmission share a Jacobian. A closed boundary uses the refracted
// half vector and the additional eta factor for radiance.
PathInterfaceEvaluation path_evaluate_interface_single(PathInterface boundary, PbrSurface material,
        float3 view, float3 outgoing)
{
    const float3 normal = material.normal;
    PathInterfaceEvaluation result =
    {};
    const float nv = dot(normal, view);
    const float nl = dot(normal, outgoing);
    if (nv <= 0.0 || nl == 0.0 || path_interface_delta(boundary, material))
    {
        return result;
    }
    const bool reflected = nl > 0.0;
    const float eta = boundary.to_ior / boundary.from_ior;
    const float3 light = !reflected && boundary.thin ? reflect(outgoing, normal) : outgoing;
    const float3 half_sum = view + light *(reflected || boundary.thin ? 1.0 : eta);
    const float half_length_squared = dot(half_sum, half_sum);
    if (!(half_length_squared > 1e-20) || !isfinite(half_length_squared))
    {
        return result;
    }
    const float3 half_vector = half_sum *(dot(normal, half_sum) < 0.0 ? -rsqrt(half_length_squared)
            : rsqrt(half_length_squared));
    const float vh = dot(view, half_vector);
    const float lh = dot(light, half_vector);
    const float nh = saturate(dot(normal, half_vector));
    if (vh <= 0.0 || lh *(boundary.thin ? abs(nl) : nl) <= 0.0 || nh <= 0.0)
    {
        return result;
    }
    const float3 fresnel = path_boundary_fresnel(boundary, material, saturate(vh));
    const float reflection_probability = path_max_channel(fresnel);
    const float normal_pdf = pbr_surface_normal_pdf(material, view, half_vector);
    const float d_v = pbr_surface_distribution(material, half_vector) * pbr_surface_visibility(material, view, outgoing);
    if (reflected)
    {
        result.scattering = fresnel *(d_v * nl);
        result.density = normal_pdf * reflection_probability /(4.0 * vh);
    }
    else if (boundary.thin)
    {
        result.scattering =(1.0 - reflection_probability) *(d_v * abs(nl));
        result.density = normal_pdf *(1.0 - reflection_probability) /(4.0 * vh);
    }
    else
    {
        const float denominator = lh + vh / eta;
        const float jacobian = abs(lh) / max(denominator * denominator, 1e-30);
        result.scattering =(1.0 - reflection_probability) * d_v *(4.0 * vh * jacobian * abs(
                        nl) /(eta * eta));
        result.density = normal_pdf *(1.0 - reflection_probability) * jacobian;
    }
    return result;
}

public PathInterfaceEvaluation path_evaluate_interface(PathInterface boundary, PbrSurface material,
        float3 view, float3 outgoing)
{
    PathInterfaceEvaluation result = path_evaluate_interface_single(boundary, material, view, outgoing);
    if (material.retroreflection > 0.0 && dot(material.normal, outgoing) > 0.0)
    {
        const PathInterfaceEvaluation retro = path_evaluate_interface_single(boundary, material,
                pbr_retro_view(material.normal, view), outgoing);
        result.scattering = lerp(result.scattering, retro.scattering, material.retroreflection);
        result.density = lerp(result.density, retro.density, material.retroreflection);
    }
    return result;
}

public float path_rgb_ior(float ior, float dispersion, int channel)
{
    // KHR_materials_dispersion's three-band Abbe approximation, as used by TajsGodot.
    const float spread =(ior - 1.0) *(dispersion / 40.0);
    return channel < 0 ? ior : max(1.0, ior +(float(channel) - 1.0) * spread);
}

public float3 path_beer_filter(float3 color, float attenuation_distance, float travel)
{
    if (attenuation_distance <= 0.0 || travel <= 0.0)
    {
        return 1.0;
    }
    // Float32 distinguishes black from arbitrarily small nonzero transmission.
    const float3 logarithm = log(max(color, 1e-30));
    const float ratio = travel / attenuation_distance;
    // Avoid 0 * infinity if the requested attenuation is below float range.
    const float3 result = exp(logarithm * min(ratio, 1e30));
    return select(color > 0.0, result, 0.0);
}
