module pbr;

public static const float pbr_pi = 3.14159265358979323846;
public static const float pbr_dielectric_f0 = 0.04;
public static const float pbr_min_roughness = 0.045;

public float pbr_schlick_weight(float cosine) {
    const float x = 1.0 - saturate(cosine);
    const float x_squared = x * x;
    return x_squared * x_squared * x;
}

public float pbr_dielectric_transmittance(float cosine) {
    return (1.0 - pbr_dielectric_f0) * (1.0 - pbr_schlick_weight(cosine));
}

public float3 pbr_normal_reflectance(float3 color, float metal) {
    return lerp(float3(pbr_dielectric_f0), color, metal);
}

// Returns the opaque base BRDF multiplied by NdotL. All directions are unit
// vectors in the same coordinate space and point away from the surface.
public float3 pbr_direct_light(float3 base_color, float roughness, float metallic,
                        float3 normal, float3 view_direction, float3 light_direction) {
    const float nl = saturate(dot(normal, light_direction));
    const float nv = saturate(dot(normal, view_direction));
    const float3 half_sum = light_direction + view_direction;
    const float half_length_squared = dot(half_sum, half_sum);
    if (nl <= 0.0 || nv <= 0.0 || half_length_squared <= 1.0e-20) {
        return float3(0.0);
    }

    const float3 half_direction = half_sum * rsqrt(half_length_squared);
    const float nh = saturate(dot(normal, half_direction));
    const float vh = saturate(dot(view_direction, half_direction));
    const float perceptual_roughness = clamp(roughness, pbr_min_roughness, 1.0);
    const float alpha = perceptual_roughness * perceptual_roughness;
    const float alpha_squared = alpha * alpha;

    // This form avoids subtracting nearly equal terms at NdotH = 1.
    const float denominator = (1.0 - nh) * (1.0 + nh) + alpha_squared * nh * nh;
    const float distribution = alpha_squared / (pbr_pi * denominator * denominator);
    const float masking = nl * sqrt(alpha_squared + (1.0 - alpha_squared) * nv * nv);
    const float shadowing = nv * sqrt(alpha_squared + (1.0 - alpha_squared) * nl * nl);
    const float visibility = 0.5 / max(masking + shadowing, 1.0e-20);

    const float metal = saturate(metallic);
    const float3 color = saturate(base_color);
    const float3 f0 = pbr_normal_reflectance(color, metal);
    const float3 fresnel = lerp(f0, float3(1.0), pbr_schlick_weight(vh));
    const float diffuse_transmission = pbr_dielectric_transmittance(nv) * pbr_dielectric_transmittance(nl);
    const float3 diffuse = color * ((1.0 - metal) * diffuse_transmission / pbr_pi);
    const float3 specular = fresnel * (distribution * visibility);
    return (diffuse + specular) * nl;
}

// Approximate diffuse and reflected environment lighting with two authored
// hemispherical colors. The output stays linear and carries no AO.
public float3 pbr_ambient_light(float3 base_color, float roughness, float metallic,
                         float3 normal, float3 view_direction, float3 ground_color, float3 sky_color) {
    const float nv = saturate(dot(normal, view_direction));
    if (nv <= 0.0) {
        return float3(0.0);
    }
    const float metal = saturate(metallic);
    const float3 color = saturate(base_color);
    const float perceptual_roughness = clamp(roughness, pbr_min_roughness, 1.0);

    // The unresolved incident direction contributes the cosine-weighted
    // average of Schlick's transmittance. The view crossing stays explicit.
    const float mean_transmittance = (1.0 - pbr_dielectric_f0) * (20.0 / 21.0);
    const float diffuse_weight = (1.0 - metal) * pbr_dielectric_transmittance(nv) * mean_transmittance;
    const float3 irradiance = lerp(ground_color, sky_color, saturate(0.5 + 0.5 * normal.y));
    const float3 diffuse = color * irradiance * diffuse_weight;

    // TajsGodot's Lazarov split-sum BRDF fit, sampled with an analytic
    // sky/ground gradient in place of a prefiltered environment texture.
    const float4 fit = perceptual_roughness * float4(-1.0, -0.0275, -0.572, 0.022) +
                       float4(1.0, 0.0425, 1.04, -0.04);
    const float a004 = min(fit.x * fit.x, exp2(-9.28 * nv)) * fit.x + fit.y;
    const float2 integrated_brdf = float2(-1.04, 1.04) * a004 + fit.zw;
    const float3 f0 = pbr_normal_reflectance(color, metal);
    const float3 specular_weight = saturate(f0 * integrated_brdf.x + integrated_brdf.y);
    const float reflected_sky = saturate(0.5 + 0.5 * reflect(-view_direction, normal).y);
    const float filtered_sky = lerp(reflected_sky, 0.5, perceptual_roughness * perceptual_roughness);
    return diffuse + lerp(ground_color, sky_color, filtered_sky) * specular_weight;
}
