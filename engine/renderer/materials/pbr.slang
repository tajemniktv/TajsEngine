module pbr;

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
    public float thickness_m;
    public float3 attenuation_color;
    public float attenuation_distance_m;
    public float dispersion;
    public bool unlit;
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

public float pbr_roughness_alpha(float roughness)
{
    const float r = clamp(roughness, pbr_min_roughness, 1.0);
    return r * r;
}

// Adapted from TajsGodot's standard_brdf_inc.glsl. Directions point outwards.
public float pbr_ggx_distribution(float nh, float alpha)
{
    const float alpha_squared = alpha * alpha;
    // Avoid cancellation for sharp lobes at NdotH near one.
    const float denominator =(1.0 - nh) *(1.0 + nh) + alpha_squared * nh * nh;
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

public float pbr_ggx_normal_pdf(float nv, float nh, float vh, float alpha)
{
    if (nv <= 0.0 || nh <= 0.0 || vh <= 0.0)
    {
        return 0.0;
    }
    return pbr_ggx_distribution(saturate(nh), alpha) * pbr_ggx_g1(nv, alpha) *(vh / nv);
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
    return vh > 0.0 ? pbr_ggx_normal_pdf(dot(n, v), dot(n, h), vh, alpha) /(4.0 * vh) : 0.0;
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

// TajsGodot's integrated directional albedo for Charlie with correlated
// visibility, tabulated in sqrt(NdotV) and perceptual roughness.
uint3 charlie_albedo_row(uint row)
{
    switch (row)
    {
        case 0:
            return uint3(0xa0ffffffu, 0x00010b34u, 0x00000000u);
        case 1:
            return uint3(0xafffffffu, 0x09193768u, 0x00000002u);
        case 2:
            return uint3(0xa0d6ffe1u, 0x182d4b71u, 0x0001040bu);
        case 3:
            return uint3(0x99bfe0bau, 0x263b5574u, 0x00040b16u);
        case 4:
            return uint3(0x97b7d0a9u, 0x32465e79u, 0x02091320u);
        case 5:
            return uint3(0x9bb7cda4u, 0x3c516780u, 0x06101c2bu);
        case 6:
            return uint3(0xa3bdd1a7u, 0x475b7189u, 0x0c182535u);
        case 7:
            return uint3(0xacc6daaeu, 0x51657b92u, 0x13202e3eu);
        case 8:
            return uint3(0xb6d1e4b7u, 0x5a6e849cu, 0x19283647u);
        case 9:
            return uint3(0xbfdaedc0u, 0x62768ca4u, 0x202e3d4eu);
        case 10:
            return uint3(0xc3dff2c6u, 0x677b91a9u, 0x25344354u);
        default:
            return uint3(0xc2ddf0c4u, 0x697d92a9u, 0x2a384656u);
    }
}

float charlie_albedo_cell(uint3 row, uint column)
{
    return float((row[column >> 2u] >>((column & 3u) * 8u)) & 255u) / 255.0;
}

public float pbr_sheen_albedo(float cosine, float roughness)
{
    const float2 lookup = saturate(float2((sqrt(saturate(cosine)) - 0.01) / 0.99,
                    (roughness - 0.07) / 0.93)) * 11.0;
    const uint2 cell = min(uint2(lookup), uint2(10));
    const float2 blend = lookup - float2(cell);
    const uint3 top = charlie_albedo_row(cell.y);
    const uint3 bottom = charlie_albedo_row(cell.y + 1u);
    return lerp(lerp(charlie_albedo_cell(top, cell.x), charlie_albedo_cell(top, cell.x + 1u),
                    blend.x),
            lerp(charlie_albedo_cell(bottom, cell.x), charlie_albedo_cell(bottom, cell.x + 1u),
                    blend.x), blend.y);
}

float charlie_lambda_fit(float cosine, float4 fit, float offset)
{
    return fit.x /(1.0 + fit.y * pow(cosine, fit.z)) + fit.w * cosine + offset;
}

float charlie_lambda(float cosine, float4 fit, float offset, float midpoint)
{
    const float log_lambda = cosine <= 0.5 ? charlie_lambda_fit(cosine, fit, offset) :
    2.0 * midpoint - charlie_lambda_fit(1.0 - cosine, fit, offset);
    return exp(log_lambda);
}

float charlie_cosine_visibility(float nv, float nl, float roughness)
{
    // Correlated visibility fit from Conty and Kulla, matching the legacy LUT.
    const float alpha = max(roughness, 0.07) * max(roughness, 0.07);
    const float shape =(1.0 - alpha) *(1.0 - alpha);
    const float4 fit = lerp(float4(21.5473, 3.82987, 0.19823, -1.97760),
            float4(25.3245, 3.32435, 0.16801, -1.27393), shape);
    const float offset = lerp(-4.32054, -4.85967, shape);
    const float midpoint = charlie_lambda_fit(0.5, fit, offset);
    const float masking = 1.0 + charlie_lambda(nv, fit, offset, midpoint) +
    charlie_lambda(nl, fit, offset, midpoint);
    return 0.25 /(max(nv, 0.0001) * masking);
}

public float pbr_coat_transmittance(float coat, float cosine)
{
    return 1.0 - coat * lerp(pbr_dielectric_f0, 1.0, pbr_schlick_weight(cosine));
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
    return pbr_fresnel(reflectance, dot(v, h)) *(pbr_ggx_distribution(saturate(dot(n, h)),
                    alpha) * pbr_ggx_visibility(nv, nl, alpha) * nl);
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
public PbrLobes pbr_evaluate_lobes(PbrSurface surface, float3 view, float3 outgoing)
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
        const float3 diffuse_albedo =
        nl > 0.0 ? surface.base_color *(1.0 - surface.diffuse_transmission) :
        surface.diffuse_transmission_color * surface.diffuse_transmission;
        const float interface_weight = pbr_dielectric_transmittance(dielectric, nv) *
                                       pbr_dielectric_transmittance(dielectric, abs(nl));
        lobes.diffuse =
        diffuse_albedo *(substrate_diffuse * substrate_weight * interface_weight * abs(
                        nl) / pbr_pi);
        const float3 half_sum = view + outgoing;
        const float half_squared = dot(half_sum, half_sum);
        if (nl > 0.0 && half_squared > 1.0e-20)
        {
            const float3 h = half_sum * rsqrt(half_squared);
            const float nh = saturate(dot(surface.normal, h));
            const float vh = dot(view, h);
            const float reflection = pbr_ggx_distribution(nh, alpha) * pbr_ggx_visibility(nv, nl,
                    alpha) *(nl * substrate_weight);
            lobes.dielectric_reflection = pbr_fresnel(dielectric,
                    vh) *((1.0 - surface.metallic) * reflection);
            lobes.metallic_reflection = pbr_fresnel(float4(surface.base_color, 1.0),
                    vh) *(surface.metallic * reflection);
            if (pbr_max_component(surface.sheen_color) > 0.0)
            {
                lobes.layers = surface.sheen_color *(charlie_distribution(nh,
                                surface.sheen_roughness) *
                     charlie_cosine_visibility(nv, saturate(nl), surface.sheen_roughness) *
                     coat_crossing_weight(surface, view, outgoing));
            }
        }
    }
    if (surface.coat > 0.0)
    {
        lobes.layers += surface.coat * ggx_reflection(float4(float3(pbr_dielectric_f0), 1.0),
                pbr_roughness_alpha(surface.coat_roughness),
                surface.coat_normal, view, outgoing);
    }
    return lobes;
}

public float3 pbr_evaluate(PbrSurface surface, float3 view, float3 outgoing)
{
    const PbrLobes lobes = pbr_evaluate_lobes(surface, view, outgoing);
    return lobes.diffuse + lobes.dielectric_reflection + lobes.metallic_reflection + lobes.layers;
}

// TajsGodot's inherited Lazarov split-sum fit. A finite-width environment
// approximation is kept separate from the shared direct-light BRDF.
public float3 pbr_environment_specular(float4 reflectance, float nv, float roughness)
{
    const float4 fit = clamp(roughness, pbr_min_roughness, 1.0) * float4(-1.0, -0.0275, -0.572,
            0.022) +
    float4(1.0, 0.0425, 1.04, -0.04);
    const float a004 = min(fit.x * fit.x, exp2(-9.28 * saturate(nv))) * fit.x + fit.y;
    const float2 integrated = float2(-1.04, 1.04) * a004 + fit.zw;
    return saturate(reflectance.rgb * integrated.x + reflectance.a * integrated.y);
}

float3 hemispherical_irradiance(float3 direction, float3 ground, float3 sky)
{
    return lerp(ground, sky, saturate(0.5 + 0.5 * direction.y));
}

float3 hemispherical_reflection(float3 direction, float roughness, float3 ground, float3 sky)
{
    const float fraction = lerp(saturate(0.5 + 0.5 * direction.y), 0.5, pbr_roughness_alpha(
                    roughness));
    return lerp(ground, sky, fraction);
}

public float3 pbr_ambient_light(PbrSurface surface, float3 view, float3 ground, float3 sky)
{
    if (surface.unlit)
    {
        return 0.0;
    }
    const float nv = saturate(dot(surface.normal, view));
    const float nc = saturate(dot(surface.coat_normal, view));
    const float4 dielectric = pbr_dielectric(surface);
    float3 base = 0.0;
    float3 sheen = 0.0;
    if (nv > 0.0)
    {
        const float3 incoming = hemispherical_irradiance(surface.normal, ground, sky);
        const float3 reverse = hemispherical_irradiance(-surface.normal, ground, sky);
        const float3 reflected = hemispherical_reflection(reflect(-view, surface.normal),
                surface.roughness, ground, sky);
        const float diffuse_weight =(1.0 - surface.metallic) *(1.0 - surface.transmission) *
                                     pbr_dielectric_transmittance(dielectric, nv) *
                                     pbr_dielectric_average_transmittance(dielectric);
        base = lerp(surface.base_color * incoming, surface.diffuse_transmission_color * reverse,
                surface.diffuse_transmission) * diffuse_weight +
        reflected * pbr_environment_specular(pbr_reflectance(surface), nv, surface.roughness);
        if (pbr_max_component(surface.sheen_color) > 0.0)
        {
            const float directional_albedo = pbr_sheen_albedo(nv, surface.sheen_roughness);
            base *= 1.0 - pbr_max_component(surface.sheen_color) * directional_albedo;
            sheen = surface.sheen_color * incoming * directional_albedo;
        }
    }
    // In the procedural environment the incoming coat crossing is unresolved.
    const float coat_weight = pbr_coat_transmittance(surface.coat,
            nc) *(1.0 - surface.coat *(pbr_dielectric_f0 +(1.0 - pbr_dielectric_f0) / 21.0));
    float3 result =(base + sheen) * coat_weight;
    if (surface.coat > 0.0 && nc > 0.0)
    {
        const float3 light = hemispherical_reflection(reflect(-view, surface.coat_normal),
                surface.coat_roughness,
                ground, sky);
        result += surface.coat * light * pbr_environment_specular(float4(float3(pbr_dielectric_f0),
                        1.0),
                nc, surface.coat_roughness);
    }
    return result;
}
