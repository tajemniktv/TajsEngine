module pbr;

import materials.thin_film;
import materials.fiber;

public static const float pbr_pi = 3.14159265358979323846;
public static const float pbr_dielectric_f0 = 0.04;
public static const float pbr_min_roughness = 0.045;

// Resolved material inputs shared by the raster evaluator and software rays.
public struct PbrSurface
{
    public float3 base_color;
    public float roughness;
    public float metallic;
    public float3 normal;
    public float3 coat_normal;
    public float ior;
    public float specular_factor;
    public float3 specular_color;
    public float coat;
    public float coat_roughness;
    public float3 sheen_color;
    public float sheen_roughness;
    public float transmission;
    public float diffuse_transmission;
    public float3 diffuse_transmission_color;
    public float slab_thickness_m;
    public float3 attenuation_color;
    public float attenuation_distance_m;
    public float dispersion;
    public bool unlit;
    public bool unlit_add_emission;
    public bool specular_glossiness;
    public float iridescence;
    public float iridescence_ior;
    public float iridescence_thickness_nm;
    public float anisotropy;
    public float3 tangent;
    public float retroreflection;
    public float scatter;
    public float3 multiscatter_color;
    public float scatter_anisotropy;
    public bool implicit_volume;
    public float interface_ior;
    public bool interface_thin;
    public bool null_interface;
    public bool medium_interface;
    public float3 medium_inside_absorption;
    public float3 medium_inside_scattering;
    public float medium_inside_anisotropy;
    public float3 medium_outside_absorption;
    public float3 medium_outside_scattering;
    public float medium_outside_anisotropy;
    public bool hair;
    public FiberMaterial fiber;
};

public float pbr_max_component(float3 color)
{
    return max(color.r, max(color.g, color.b));
}

public float pbr_schlick_weight(float cosine)
{
    const float x = 1.0 - saturate(cosine);
    const float x_squared = x * x;
    return x_squared * x_squared * x;
}

public float3 pbr_fresnel(float4 reflectance, float cosine)
{
    return lerp(reflectance.rgb, float3(reflectance.a), pbr_schlick_weight(cosine));
}

public float4 pbr_dielectric(PbrSurface surface)
{
    if (surface.specular_glossiness)
    {
        return float4(saturate(surface.specular_color), 1.0);
    }
    const float ratio =(surface.ior - 1.0) /(surface.ior + 1.0);
    // KHR_materials_ior defines zero as the compatibility mode with unit F0.
    const float f0 = surface.ior == 0.0 ? 1.0 :
    surface.ior == 1.5 ? pbr_dielectric_f0 : ratio * ratio;
    // Equal media have no optical interface, including at grazing angles.
    // Keeping Schlick's unit F90 here would add reflected energy to IOR-one glass.
    const float f90 = surface.ior == 1.0 ? 0.0 : 1.0;
    return float4(saturate(f0 * surface.specular_color), f90) * surface.specular_factor;
}

public float4 pbr_reflectance(PbrSurface surface)
{
    return lerp(pbr_dielectric(surface), float4(surface.base_color, 1.0), surface.metallic);
}

public float3 pbr_surface_fresnel(PbrSurface surface, float4 reflectance, float cosine)
{
    const float3 base = pbr_fresnel(reflectance, cosine);
    [branch] if (surface.iridescence > 0.0 && surface.iridescence_thickness_nm > 0.0)
        return lerp(base, thin_film_fresnel(reflectance.rgb, surface.iridescence_ior,
                surface.iridescence_thickness_nm, cosine), surface.iridescence);
    return base;
}

public float3 pbr_surface_fresnel(PbrSurface surface, float cosine)
{
    return pbr_surface_fresnel(surface, pbr_reflectance(surface), cosine);
}

public float pbr_dielectric_transmittance(float4 reflectance, float cosine)
{
    const float blend = pbr_schlick_weight(cosine);
    return(1.0 - pbr_max_component(reflectance.rgb)) *(1.0 - blend) +(1.0 - reflectance.a) * blend;
}

public float pbr_dielectric_average_transmittance(float4 reflectance)
{
    // Integral of Schlick's weight against the cosine-weighted hemisphere.
    return((1.0 - pbr_max_component(reflectance.rgb)) * 20.0 +(1.0 - reflectance.a)) / 21.0;
}

public float3 pbr_specular_transmittance(PbrSurface surface, float cosine)
{
    return saturate(1.0 - pbr_surface_fresnel(surface, pbr_dielectric(surface), cosine));
}

public float pbr_surface_transmittance(PbrSurface surface, float cosine)
{
    return saturate(1.0 - pbr_max_component(pbr_surface_fresnel(surface, pbr_dielectric(surface), cosine)));
}

public float pbr_diffuse_transmittance(PbrSurface surface, float cosine)
{
    // The archived workflow defines diffuse albedo using the maximum measured
    // F0 channel; retain that exact workflow instead of converting to metalness.
    return surface.specular_glossiness ? 1.0 - pbr_max_component(saturate(surface.specular_color)) :
            pbr_surface_transmittance(surface, cosine);
}

public float pbr_average_transmittance(PbrSurface surface)
{
    if (surface.specular_glossiness)
    {
        return 1.0;
    }
    if (surface.iridescence <= 0.0 || surface.iridescence_thickness_nm <= 0.0)
    {
        return pbr_dielectric_average_transmittance(pbr_dielectric(surface));
    }
    // Four Gauss-Legendre nodes integrate the cosine-weighted incoming crossing.
    const float4 nodes = float4(0.0694318442, 0.3300094782, 0.6699905218, 0.9305681558);
    const float4 weights = float4(0.3478548451, 0.6521451549, 0.6521451549, 0.3478548451);
    float integral = 0.0;
    [unroll] for (uint i = 0u; i < 4u; ++i)
    {
        integral += nodes[i] * weights[i] * pbr_surface_transmittance(surface, nodes[i]);
    }
    return integral;
}

public float3 pbr_reference_tangent(float3 normal)
{
    const float3 axis = abs(normal.z) < 0.999 ? float3(0.0, 0.0, 1.0) : float3(0.0, 1.0, 0.0);
    return normalize(cross(axis, normal));
}

public float3 pbr_project_tangent(float3 normal, float3 tangent)
{
    tangent -= normal * dot(normal, tangent);
    const float length_squared = dot(tangent, tangent);
    return isfinite(length_squared) && length_squared > 1.0e-20 ?
            tangent * rsqrt(length_squared) : pbr_reference_tangent(normal);
}

public float pbr_tangent_angle(float3 normal, float3 tangent)
{
    const float3 reference = pbr_reference_tangent(normal);
    return atan2(dot(cross(normal, reference), tangent), dot(reference, tangent));
}

public float3 pbr_tangent_from_angle(float3 normal, float angle)
{
    const float3 reference = pbr_reference_tangent(normal);
    return cos(angle) * reference + sin(angle) * cross(normal, reference);
}

public float pbr_roughness_alpha(float roughness)
{
    const float r = clamp(roughness, pbr_min_roughness, 1.0);
    return r * r;
}

public float2 pbr_anisotropic_alpha(PbrSurface surface)
{
    const float alpha = pbr_roughness_alpha(surface.roughness);
    return float2(lerp(alpha, 1.0, surface.anisotropy * surface.anisotropy), alpha);
}

public float3 pbr_surface_local(PbrSurface surface, float3 direction)
{
    return float3(dot(surface.tangent, direction), dot(cross(surface.normal, surface.tangent), direction),
            dot(surface.normal, direction));
}

public float3 pbr_surface_world(PbrSurface surface, float3 direction)
{
    return surface.tangent * direction.x + cross(surface.normal, surface.tangent) * direction.y +
            surface.normal * direction.z;
}

public FiberContext pbr_fiber_context(PbrSurface surface, float3 view)
{
    return fiber_context(surface.fiber, surface.ior, pbr_surface_local(surface, view));
}

public float pbr_surface_distribution(PbrSurface surface, float3 half_vector)
{
    if (surface.anisotropy <= 0.0)
    {
        return pbr_ggx_distribution(surface.normal, half_vector, pbr_roughness_alpha(surface.roughness));
    }
    const float2 alpha = pbr_anisotropic_alpha(surface);
    const float3 local = pbr_surface_local(surface, half_vector);
    const float3 scaled = float3(local.xy / alpha, local.z);
    const float denominator = dot(scaled, scaled);
    return 1.0 / (pbr_pi * alpha.x * alpha.y * denominator * denominator);
}

public float pbr_surface_visibility(PbrSurface surface, float3 view, float3 outgoing)
{
    if (surface.anisotropy <= 0.0)
    {
        return pbr_ggx_visibility(saturate(dot(surface.normal, view)), saturate(abs(dot(surface.normal, outgoing))),
                pbr_roughness_alpha(surface.roughness));
    }
    const float2 alpha = pbr_anisotropic_alpha(surface);
    const float3 v = pbr_surface_local(surface, view);
    const float3 l = pbr_surface_local(surface, outgoing);
    const float from_view = abs(l.z) * length(float3(v.xy * alpha, v.z));
    const float from_light = abs(v.z) * length(float3(l.xy * alpha, l.z));
    return 0.5 / max(from_view + from_light, 1.0e-20);
}

public float pbr_surface_g1(PbrSurface surface, float3 view)
{
    if (surface.anisotropy <= 0.0)
    {
        return pbr_ggx_g1(saturate(dot(surface.normal, view)), pbr_roughness_alpha(surface.roughness));
    }
    const float3 local = pbr_surface_local(surface, view);
    const float nv = max(local.z, 0.0);
    return 2.0 * nv / max(nv + length(float3(local.xy * pbr_anisotropic_alpha(surface), nv)), 1.0e-20);
}

public float pbr_surface_normal_pdf(PbrSurface surface, float3 view, float3 half_vector)
{
    const float nv = dot(surface.normal, view);
    const float nh = dot(surface.normal, half_vector);
    const float vh = dot(view, half_vector);
    return nv > 0.0 && nh > 0.0 && vh > 0.0 ?
            pbr_surface_distribution(surface, half_vector) * pbr_surface_g1(surface, view) * (vh / nv) : 0.0;
}

public float pbr_surface_reflection_pdf(PbrSurface surface, float3 view, float3 outgoing)
{
    const float3 sum = view + outgoing;
    const float squared_length = dot(sum, sum);
    if (squared_length <= 1.0e-20)
    {
        return 0.0;
    }
    const float3 half_vector = sum * rsqrt(squared_length);
    const float vh = dot(view, half_vector);
    return vh > 0.0 ? pbr_surface_normal_pdf(surface, view, half_vector) / (4.0 * vh) : 0.0;
}

public float3 pbr_retro_view(float3 normal, float3 view)
{
    return reflect(-view, normal);
}

public float pbr_base_reflection_pdf(PbrSurface surface, float3 view, float3 outgoing)
{
    const float ordinary = pbr_surface_reflection_pdf(surface, view, outgoing);
    return surface.retroreflection > 0.0 ? lerp(ordinary,
            pbr_surface_reflection_pdf(surface, pbr_retro_view(surface.normal, view), outgoing), surface.retroreflection) : ordinary;
}

public float pbr_thin_scatter(PbrSurface surface)
{
    return surface.implicit_volume ? 0.0 : surface.scatter;
}

public float pbr_specular_transmission(PbrSurface surface)
{
    return surface.transmission * (1.0 - pbr_thin_scatter(surface));
}

public float3 pbr_scatter_albedo(PbrSurface surface, bool transmitted)
{
    const float fraction = (1.0 + (transmitted ? surface.scatter_anisotropy : -surface.scatter_anisotropy)) * 0.5;
    return surface.multiscatter_color * ((1.0 - surface.metallic) * surface.transmission * pbr_thin_scatter(surface) * fraction);
}

// Adapted from TajsGodot's standard_brdf_inc.glsl. Directions point outwards.
public float pbr_ggx_distribution(float3 n, float3 h, float alpha)
{
    const float alpha_squared = alpha * alpha;
    // Near the mirror peak N.H can round to one while the transverse
    // components still resolve the lobe. Evaluate sin² directly for both
    // the BSDF and the visible-normal density.
    const float3 transverse = cross(n, h);
    const float nh = saturate(dot(n, h));
    const float denominator = dot(transverse, transverse) + alpha_squared * nh * nh;
    return alpha_squared /(pbr_pi * denominator * denominator);
}

public float pbr_ggx_visibility(float nv, float nl, float alpha)
{
    const float a2 = alpha * alpha;
    const float from_view = nl * sqrt(a2 +(1.0 - a2) * nv * nv);
    const float from_light = nv * sqrt(a2 +(1.0 - a2) * nl * nl);
    return 0.5 / max(from_view + from_light, 1.0e-20);
}

public float pbr_ggx_g1(float nv, float alpha)
{
    const float a2 = alpha * alpha;
    return 2.0 * nv / max(nv + sqrt(a2 +(1.0 - a2) * nv * nv), 1.0e-20);
}

public float pbr_ggx_normal_pdf(float3 n, float3 h, float nv, float vh, float alpha)
{
    if (nv <= 0.0 || dot(n, h) <= 0.0 || vh <= 0.0)
    {
        return 0.0;
    }
    return pbr_ggx_distribution(n, h, alpha) * pbr_ggx_g1(nv, alpha) *(vh / nv);
}

// Dupuy and Benyoub's spherical-cap VNDF, as used by TajsGodot.
// Reflections below the normal consume a sample with zero contribution.
public float3 pbr_sample_ggx_vndf(float3 view_local, float alpha, float2 xi)
{
    const float3 stretched = normalize(float3(view_local.xy * alpha, view_local.z));
    const float z = 1.0 - xi.y *(1.0 + stretched.z);
    const float radius = sqrt(max(0.0, 1.0 - z * z));
    const float angle = 2.0 * pbr_pi * xi.x;
    const float3 half_sum = stretched + float3(radius * float2(cos(angle), sin(angle)), z);
    return normalize(float3(half_sum.xy * alpha, max(half_sum.z, 1.0e-20)));
}

public float3 pbr_sample_surface_normal(PbrSurface surface, float3 view, float2 xi)
{
    const float2 alpha = pbr_anisotropic_alpha(surface);
    const float3 local = pbr_surface_local(surface, view);
    const float3 stretched = normalize(float3(local.xy * alpha, local.z));
    const float z = 1.0 - xi.y * (1.0 + stretched.z);
    const float radius = sqrt(max(0.0, 1.0 - z * z));
    const float angle = 2.0 * pbr_pi * xi.x;
    const float3 sum = stretched + float3(radius * float2(cos(angle), sin(angle)), z);
    const float3 half_local = normalize(float3(sum.xy * alpha, max(sum.z, 1.0e-20)));
    return half_local.x * surface.tangent + half_local.y * cross(surface.normal, surface.tangent) +
            half_local.z * surface.normal;
}

public float pbr_ggx_reflection_pdf(float3 n, float3 v, float3 l, float alpha)
{
    const float3 half_sum = v + l;
    const float length_squared = dot(half_sum, half_sum);
    if (length_squared <= 1.0e-20)
    {
        return 0.0;
    }
    const float3 h = half_sum * rsqrt(length_squared);
    const float vh = dot(v, h);
    return vh > 0.0 ? pbr_ggx_normal_pdf(n, h, dot(n, v), vh, alpha) /(4.0 * vh) : 0.0;
}

float charlie_exponent(float roughness)
{
    const float r = max(roughness, 0.07);
    return 1.0 /(r * r);
}

float charlie_distribution(float nh, float roughness)
{
    const float exponent = charlie_exponent(roughness);
    return(2.0 + exponent) * pow(max(0.0, 1.0 - nh * nh), 0.5 * exponent) /(2.0 * pbr_pi);
}

public float3 pbr_sample_charlie(float roughness, float2 xi)
{
    const float radius = pow(xi.x, 1.0 /(2.0 + charlie_exponent(roughness)));
    const float angle = 2.0 * pbr_pi * xi.y;
    return float3(radius * float2(cos(angle), sin(angle)), sqrt(max(0.0, 1.0 - radius * radius)));
}

public float pbr_charlie_reflection_pdf(float3 n, float3 v, float3 l, float roughness)
{
    const float3 half_sum = v + l;
    const float length_squared = dot(half_sum, half_sum);
    if (length_squared <= 1.0e-20)
    {
        return 0.0;
    }
    const float3 h = half_sum * rsqrt(length_squared);
    const float vh = dot(v, h);
    const float nh = saturate(dot(n, h));
    return vh > 0.0 ? charlie_distribution(nh, roughness) * nh /(4.0 * vh) : 0.0;
}

// Directional reflectance of Charlie with height-correlated Smith masking.
// Regenerate with tools/validation/charlie_albedo.py.
uint4 charlie_albedo_row(uint row)
{
    switch (row)
    {
        case 0:
            return uint4(0xd1e1f0ffu, 0x859aadc0u, 0x2941586fu, 0x01010615u);
        case 1:
            return uint4(0xd3e2f1ffu, 0x8a9eb1c2u, 0x32485f75u, 0x01020b1cu);
        case 2:
            return uint4(0xd5e3f1ffu, 0x8fa2b3c5u, 0x3a50657bu, 0x01041124u);
        case 3:
            return uint4(0xd6e4f2ffu, 0x92a5b6c6u, 0x41566b7fu, 0x0107172cu);
        case 4:
            return uint4(0xd7e5f2ffu, 0x96a7b8c8u, 0x485c7083u, 0x010c1e33u);
        case 5:
            return uint4(0xd7e5f2ffu, 0x99a9bac9u, 0x4e617587u, 0x02112539u);
        case 6:
            return uint4(0xd8e5f2ffu, 0x9babbbcau, 0x5366788au, 0x05172b3fu);
        case 7:
            return uint4(0xd8e6f2ffu, 0x9dacbccau, 0x576a7b8cu, 0x081c3044u);
        case 8:
            return uint4(0xd8e6f2ffu, 0x9eadbccbu, 0x5b6c7e8eu, 0x0d223649u);
        case 9:
            return uint4(0xd9e6f2ffu, 0x9faebdcbu, 0x5e6f7f90u, 0x11273a4cu);
        case 10:
            return uint4(0xd9e6f2ffu, 0xa0afbdcbu, 0x61718191u, 0x162b3e50u);
        case 11:
            return uint4(0xd9e6f2ffu, 0xa0afbdcbu, 0x63738292u, 0x1b2f4152u);
        case 12:
            return uint4(0xd8e5f2ffu, 0xa1afbdcbu, 0x65748392u, 0x1f334455u);
        case 13:
            return uint4(0xd8e5f2ffu, 0xa1afbdcbu, 0x66758493u, 0x23364757u);
        case 14:
            return uint4(0xd8e5f2ffu, 0xa1afbdcbu, 0x68768593u, 0x27394959u);
        default:
            return uint4(0xd8e5f2ffu, 0xa1afbdcbu, 0x69778593u, 0x2a3c4b5au);
    }
}

float charlie_albedo_cell(uint4 row, uint column)
{
    return float((row[column >> 2u] >> ((column & 3u) * 8u)) & 255u) / 255.0;
}

public float pbr_sheen_albedo(float cosine, float roughness)
{
    // Resolve the grazing falloff on the scale of the authored width.
    const float r = max(roughness, 0.07);
    const float mu = saturate(cosine);
    const float x = mu * (1.0 + r) / (mu + r);
    const float2 lookup = saturate(float2((sqrt(1.0 + 48.0 * x) - 1.0) / 6.0,
            (r - 0.07) / 0.93)) * 15.0;
    const uint2 cell = min(uint2(lookup), uint2(14));
    const float2 blend = lookup - float2(cell);
    const uint4 top = charlie_albedo_row(cell.y);
    const uint4 bottom = charlie_albedo_row(cell.y + 1u);
    return lerp(lerp(charlie_albedo_cell(top, cell.x), charlie_albedo_cell(top, cell.x + 1u), blend.x),
            lerp(charlie_albedo_cell(bottom, cell.x), charlie_albedo_cell(bottom, cell.x + 1u), blend.x), blend.y);
}

// Fit mu * (0.5 + Lambda(mu)) to the projected area of the same Charlie
// distribution used for reflection and sampling. Keep the product finite
// through grazing instead of clamping the view cosine in the BRDF.
float charlie_projected_area(float mu, float alpha, float grazing_squared)
{
    const float axial = 0.25 * mu * mu;
    const float area_squared = grazing_squared * (1.0 - mu * mu) + axial;
    const float t = axial / area_squared;
    const float correction = 0.173 / (1.0 + 1.5 * alpha + (0.68 + 1.6 * alpha) * t);
    return sqrt(area_squared) * (1.0 - correction * t * (1.0 - t));
}

float charlie_cosine_visibility(float nv, float nl, float roughness)
{
    const float r = max(roughness, 0.07);
    const float a = r * r;
    // Squared grazing limit of the projected area, fitted over r in [0.07, 1].
    const float k2 = 0.15915494 / a + 0.239244 + a * (0.015154 + a * (-0.012567 + 0.004328 * a));
    const float projected = nl * charlie_projected_area(nv, a, k2) + nv * charlie_projected_area(nl, a, k2);
    return 0.25 * nl / projected;
}

public float pbr_coat_transmittance(float coat, float cosine)
{
    return 1.0 - coat * lerp(pbr_dielectric_f0, 1.0, pbr_schlick_weight(cosine));
}

// Evaluate emission toward the observer exactly once. Material previews
// and mesh-light sampling can still request the uncoated source.
public float3 pbr_emission(PbrSurface surface, float3 emission, float3 view)
{
    if (surface.unlit)
        return surface.base_color + (surface.unlit_add_emission ? emission : float3(0.0));
    return emission * pbr_coat_transmittance(surface.coat, dot(surface.coat_normal, view));
}

public static const uint pbr_view_independent = 4u;

public float3 pbr_shading_normal(float3 normal, float3 geometric, float3 view, uint correction = 0u)
{
    // Keep the frame fixed for the oriented side. Reflection already
    // requires both directions above the shading horizon.
    if (correction == pbr_view_independent)
        return dot(normal, geometric) > 0.0 ? normal : geometric;

    const bool visible = dot(normal, view) > 0.0 && dot(normal, geometric) > 0.0;
    if (visible || (correction & 2u) == 0u)
        return visible ? normal : geometric;

    // Move along the arc toward the geometric normal. At the tangent
    // boundary the view may still be behind the normal. In that case
    // solve dot(tangent + height * geometric, view) = 0 without division.
    const float facing = dot(geometric, view);
    const float3 tangent = normal - dot(normal, geometric) * geometric;
    if (!(facing > 0.0 && dot(tangent, tangent) > 1e-12))
        return geometric;
    const float3 boundary = normalize(facing * tangent + max(0.0, -dot(tangent, view)) * geometric);
    // Move just inside both open hemispheres before guide quantization.
    return normalize(boundary + geometric / 255.0);
}

float coat_crossing_weight(PbrSurface surface, float3 view, float3 outgoing)
{
    return surface.coat > 0.0 ?
    pbr_coat_transmittance(surface.coat, abs(dot(surface.coat_normal, view))) *
        pbr_coat_transmittance(surface.coat, abs(dot(surface.coat_normal, outgoing))) : 1.0;
}

public float pbr_substrate_transmittance(PbrSurface surface, float3 view, float3 outgoing)
{
    float weight = coat_crossing_weight(surface, view, outgoing);
    const float sheen = pbr_max_component(surface.sheen_color);
    if (sheen > 0.0)
    {
        const float view_albedo = pbr_sheen_albedo(abs(dot(surface.normal, view)),
                surface.sheen_roughness);
        const float light_albedo = pbr_sheen_albedo(abs(dot(surface.normal, outgoing)),
                surface.sheen_roughness);
        weight *= 1.0 - sheen * max(view_albedo, light_albedo);
    }
    return weight;
}

float3 ggx_reflection(float4 reflectance, float alpha, float3 n, float3 v, float3 l)
{
    const float nv = saturate(dot(n, v));
    const float nl = saturate(dot(n, l));
    const float3 half_sum = v + l;
    const float length_squared = dot(half_sum, half_sum);
    if (nv <= 0.0 || nl <= 0.0 || length_squared <= 1.0e-20)
    {
        return 0.0;
    }
    const float3 h = half_sum * rsqrt(length_squared);
    return pbr_fresnel(reflectance, dot(v, h)) *(pbr_ggx_distribution(n, h, alpha) * pbr_ggx_visibility(nv, nl, alpha) * nl);
}

public struct PbrLobes
{
    public float3 diffuse;
    public float3 dielectric_reflection;
    public float3 metallic_reflection;
    public float3 layers;
};

// Each lobe owns its cosine factor. The coat can reflect light that the
// substrate normal does not see. Transport adds the refractive interface BSDF.
public PbrLobes pbr_evaluate_lobes(PbrSurface surface, float3 geometric, float3 view, float3 outgoing,
        bool diffuse = true, bool specular = true)
{
    PbrLobes lobes =
    {};
    if (surface.unlit)
    {
        return lobes;
    }
    const float nv = saturate(dot(surface.normal, view));
    const float nl = clamp(dot(surface.normal, outgoing), -1.0, 1.0);
    const float4 dielectric = pbr_dielectric(surface);
    const float substrate_weight = pbr_substrate_transmittance(surface, view, outgoing);
    const float alpha = pbr_roughness_alpha(surface.roughness);
    const float substrate_diffuse =(1.0 - surface.metallic) *(1.0 - surface.transmission);
    if (nv > 0.0 && nl != 0.0)
    {
        if (diffuse)
        {
            const float3 diffuse_albedo =
            nl > 0.0 ? surface.base_color *(1.0 - surface.diffuse_transmission) :
            surface.diffuse_transmission_color * surface.diffuse_transmission;
            const float interface_weight = pbr_diffuse_transmittance(surface, nv) *
                    (surface.specular_glossiness ? 1.0 : pbr_surface_transmittance(surface, abs(nl)));
            lobes.diffuse =
            diffuse_albedo *(substrate_diffuse * substrate_weight * interface_weight * abs(
                            nl) / pbr_pi);
            if (pbr_thin_scatter(surface) > 0.0)
            {
                lobes.diffuse += pbr_scatter_albedo(surface, nl < 0.0) *
                        (substrate_weight * interface_weight * abs(nl) / pbr_pi);
            }
        }
        const float3 half_sum = view + outgoing;
        const float half_squared = dot(half_sum, half_sum);
        if (specular && nl > 0.0 && half_squared > 1.0e-20)
        {
            const float3 h = half_sum * rsqrt(half_squared);
            const float nh = saturate(dot(surface.normal, h));
            const float vh = dot(view, h);
            const float reflection = pbr_surface_distribution(surface, h) * pbr_surface_visibility(surface, view,
                    outgoing) *(nl * substrate_weight);
            lobes.dielectric_reflection = pbr_surface_fresnel(surface, dielectric,
                    vh) *((1.0 - surface.metallic) * reflection);
            lobes.metallic_reflection = pbr_surface_fresnel(surface, float4(surface.base_color, 1.0),
                    vh) *(surface.metallic * reflection);
            if (surface.retroreflection > 0.0)
            {
                const float3 retro_view = pbr_retro_view(surface.normal, view);
                const float3 retro_sum = retro_view + outgoing;
                const float retro_squared = dot(retro_sum, retro_sum);
                float3 retro_dielectric = 0.0;
                float3 retro_metallic = 0.0;
                if (retro_squared > 1.0e-20)
                {
                    const float3 retro_half = retro_sum * rsqrt(retro_squared);
                    const float retro_vh = dot(retro_view, retro_half);
                    const float retro_response = pbr_surface_distribution(surface, retro_half) *
                            pbr_surface_visibility(surface, retro_view, outgoing) * (nl * substrate_weight);
                    retro_dielectric = pbr_surface_fresnel(surface, dielectric, retro_vh) *
                            ((1.0 - surface.metallic) * retro_response);
                    retro_metallic = pbr_surface_fresnel(surface, float4(surface.base_color, 1.0), retro_vh) *
                            (surface.metallic * retro_response);
                }
                lobes.dielectric_reflection = lerp(lobes.dielectric_reflection, retro_dielectric, surface.retroreflection);
                lobes.metallic_reflection = lerp(lobes.metallic_reflection, retro_metallic, surface.retroreflection);
            }
            if (pbr_max_component(surface.sheen_color) > 0.0)
            {
                lobes.layers = surface.sheen_color *(charlie_distribution(nh,
                                surface.sheen_roughness) *
                     charlie_cosine_visibility(nv, saturate(nl), surface.sheen_roughness) *
                     coat_crossing_weight(surface, view, outgoing));
            }
        }
    }
    if (specular && surface.coat > 0.0)
    {
        lobes.layers += surface.coat * ggx_reflection(float4(float3(pbr_dielectric_f0), 1.0),
                pbr_roughness_alpha(surface.coat_roughness),
                surface.coat_normal, view, outgoing);
    }
    // A mapped normal can face a light below the actual triangle.
    // Never turn reflection into transmission at a geometric horizon.
    const float gl = dot(geometric, outgoing);
    if (gl * nl <= 0.0)
    {
        lobes.diffuse = 0.0;
        lobes.dielectric_reflection = 0.0;
        lobes.metallic_reflection = 0.0;
    }
    if (gl <= 0.0)
        lobes.layers = 0.0;
    return lobes;
}

public float3 material_optical_depth(float3 color)
{
    // Keep every normal binary32 transmission. The smallest normal gives
    // collision sampling a finite depth for black even on flush-to-zero GPUs.
    return -log(clamp(color, 1.17549435e-38, 1.0));
}

public float3 material_beer_filter(float3 color, float attenuation_distance, float travel)
{
    if (attenuation_distance <= 0.0 || travel <= 0.0)
    {
        return 1.0;
    }
    const float ratio = travel / attenuation_distance;
    // Avoid 0 * infinity if the requested attenuation is below float range.
    const float3 result = exp(-material_optical_depth(color) * min(ratio, 1e30));
    return select(color > 0.0, result, 0.0);
}

public float3 material_slab_attenuation(PbrSurface material, float3 direction)
{
    const float slab_distance = material.slab_thickness_m / max(0.001, abs(dot(material.normal, direction)));
    return material_beer_filter(material.attenuation_color, material.attenuation_distance_m, slab_distance);
}

public float3 pbr_fiber_response(PbrSurface surface, float3 view, float3 outgoing)
{
    return fiber_evaluate(pbr_fiber_context(surface, view), pbr_surface_local(surface, outgoing)).response;
}

// Only the lit lobes are selected. Layer attenuation and the authored
// energy split still apply when an individual contribution is hidden.
public struct SurfaceLobes
{
    public bool diffuse;
    public bool specular;
    public bool transmission;
};

public bool pbr_can_transmit_direct(PbrSurface surface, SurfaceLobes enabled)
{
    if (surface.hair)
        return enabled.specular;
    surface.implicit_volume = false;
    return enabled.transmission && (surface.diffuse_transmission > 0.0 || any(pbr_scatter_albedo(surface, true) > 0.0));
}

// A single evaluation may feed both camera radiance and a screen
// source. Keep the lobes separate until each reader selects its share.
public struct SurfaceResponse
{
    public float3 diffuse;
    public float3 specular;
    public float3 transmission;

    public float3 total() { return diffuse + specular + transmission; }

    public float3 selected(SurfaceLobes enabled)
    {
        return (enabled.diffuse ? diffuse : float3(0.0)) +
                (enabled.specular ? specular : float3(0.0)) +
                (enabled.transmission ? transmission : float3(0.0));
    }
};

// Interactive hits approximate volumetric transmission by a slab. Paths
// instead evaluate the boundary and integrate the traversed medium segment.
public SurfaceResponse pbr_composable_direct(PbrSurface surface, float3 geometric, float3 view,
        float3 outgoing, SurfaceLobes enabled)
{
    SurfaceResponse response = {};
    if (surface.hair)
    {
        if (enabled.specular)
            response.specular = pbr_fiber_response(surface, view, outgoing);
        return response;
    }
    const bool back = dot(geometric, outgoing) <= 0.0;
    if (back ? !pbr_can_transmit_direct(surface, enabled) : !enabled.diffuse && !enabled.specular)
        return response;
    surface.implicit_volume = false;
    const PbrLobes lobes = pbr_evaluate_lobes(surface, geometric, view, outgoing,
            back ? enabled.transmission : enabled.diffuse, !back && enabled.specular);
    if (back)
        response.transmission = lobes.diffuse * material_slab_attenuation(surface, outgoing);
    else
        response.diffuse = lobes.diffuse;
    response.specular = lobes.dielectric_reflection + lobes.metallic_reflection + lobes.layers;
    return response;
}

public float3 pbr_environment_direction(PbrSurface surface, float3 view)
{
    if (surface.anisotropy <= 0.0)
    {
        return reflect(-view, surface.normal);
    }
    // Single-sample PMREM approximation described by KHR_materials_anisotropy.
    const float3 bitangent = cross(surface.normal, surface.tangent);
    const float3 projected_view = view - bitangent * dot(bitangent, view);
    const float length_squared = dot(projected_view, projected_view);
    const float3 bend = length_squared > 1.0e-20 ? projected_view * rsqrt(length_squared) : surface.normal;
    const float retained = 1.0 - surface.anisotropy * (1.0 - surface.roughness);
    const float retained_squared = retained * retained;
    const float3 normal = normalize(lerp(bend, surface.normal, retained_squared * retained_squared));
    return normalize(lerp(reflect(-view, normal), normal, surface.roughness * surface.roughness));
}
