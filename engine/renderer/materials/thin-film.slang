module thin_film;

// RGB form of Belcour and Barla's thin-film microfacet model, with the
// two-harmonic spectral sensitivity fit specified by KHR_materials_iridescence.
// https://github.com/KhronosGroup/glTF/blob/main/extensions/2.0/Khronos/KHR_materials_iridescence/README.md
// Thickness is in nanometers. All reflectances use linear Rec.709 primaries.
float3 thin_film_sensitivity(float optical_distance_nm, float3 phase_shift)
{
    const float phase = optical_distance_nm * 6.283185307179586 * 1.0e-9;
    const float3 spread = float3(4.3278e9, 9.3046e9, 6.6121e9);
    const float3 frequency = float3(1.6810e6, 1.7953e6, 2.2084e6);
    const float3 amplitude = float3(5.4856e-13, 4.4201e-13, 5.2481e-13);
    float3 xyz = amplitude * sqrt(6.283185307179586 * spread) *
            exp(-phase * phase * spread) * cos(phase * frequency + phase_shift);
    xyz.x += 9.7470e-14 * sqrt(6.283185307179586 * 4.5282e9) *
            exp(-phase * phase * 4.5282e9) * cos(phase * 2.2399e6 + phase_shift.x);
    xyz /= 1.0685e-7;
    return float3(dot(float3(3.2404542, -1.5371385, -0.4985314), xyz),
                  dot(float3(-0.9692660, 1.8760108, 0.0415560), xyz),
                  dot(float3(0.0556434, -0.2040259, 1.0572252), xyz));
}

float thin_film_schlick(float cosine)
{
    const float remaining = 1.0 - saturate(cosine);
    const float square = remaining * remaining;
    return square * square * remaining;
}

float3 thin_film_fresnel_impl(float3 substrate_f0, float film_ior, float thickness_nm,
        float cosine)
{
    const float3 f0 = saturate(substrate_f0);
    const float incident_cosine = saturate(cosine);
    if (thickness_nm <= 0.0)
    {
        return lerp(f0, float3(1.0), thin_film_schlick(incident_cosine));
    }
    // Suppress the finite-harmonic discontinuity as a film approaches zero.
    const float eta = lerp(1.0, max(1.0, film_ior), smoothstep(0.0, 0.03, thickness_nm));
    const float transmitted_cosine_squared = 1.0 -
            (1.0 - incident_cosine * incident_cosine) / (eta * eta);
    if (transmitted_cosine_squared <= 0.0)
    {
        return 1.0;
    }
    const float transmitted_cosine = sqrt(transmitted_cosine_squared);
    const float top_ratio = (eta - 1.0) / (eta + 1.0);
    const float top_reflectance = lerp(top_ratio * top_ratio, 1.0,
            thin_film_schlick(incident_cosine));
    const float top_transmittance = 1.0 - top_reflectance;
    // F0 alone does not identify a conductor's complex IOR. The Khronos model
    // uses this real-IOR equivalent for both the dielectric and metal substrate.
    const float3 root_f0 = sqrt(min(f0, float3(0.9999)));
    const float3 substrate_ior = (1.0 + root_f0) / (1.0 - root_f0);
    const float3 bottom_ratio = (substrate_ior - eta) / (substrate_ior + eta);
    const float3 bottom_reflectance = lerp(bottom_ratio * bottom_ratio, float3(1.0),
            thin_film_schlick(transmitted_cosine));
    const float3 round_trip = clamp(top_reflectance * bottom_reflectance, 1.0e-5, 0.9999);
    const float3 leakage = top_transmittance * top_transmittance * bottom_reflectance /
            (1.0 - round_trip);
    float3 reflected = top_reflectance + leakage;
    float3 harmonic_amplitude = leakage - top_transmittance;
    const float3 phase = float3(3.141592653589793) +
            float3(substrate_ior.x < eta ? 3.141592653589793 : 0.0,
                   substrate_ior.y < eta ? 3.141592653589793 : 0.0,
                   substrate_ior.z < eta ? 3.141592653589793 : 0.0);
    const float optical_distance = 2.0 * eta * thickness_nm * transmitted_cosine;
    [unroll] for (uint harmonic = 1u; harmonic <= 2u; ++harmonic)
    {
        harmonic_amplitude *= sqrt(round_trip);
        reflected += 2.0 * harmonic_amplitude * thin_film_sensitivity(
                float(harmonic) * optical_distance, float(harmonic) * phase);
    }
    return max(reflected, 0.0);
}

// Scalar call ABI is required by the SM 6.8 DXIL validator. The vector wrapper
// remains inline while the expensive two-harmonic spectral fit is shared.
[noinline]
void thin_film_fresnel_shared(float f0_r, float f0_g, float f0_b, float film_ior,
        float thickness_nm, float cosine, out float r, out float g, out float b)
{
    const float3 result = thin_film_fresnel_impl(float3(f0_r, f0_g, f0_b), film_ior, thickness_nm, cosine);
    r = result.r;
    g = result.g;
    b = result.b;
}

public float3 thin_film_fresnel(float3 substrate_f0, float film_ior, float thickness_nm, float cosine)
{
    float r, g, b;
    thin_film_fresnel_shared(substrate_f0.r, substrate_f0.g, substrate_f0.b, film_ior, thickness_nm, cosine, r, g, b);
    return float3(r, g, b);
}
