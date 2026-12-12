module fiber;

// PBRT v4, Scattering from Hair, §9.9. The three resolved paths are surface
// reflection, two transmissions, and transmission–reflection–transmission.
// All higher orders share an azimuthally uniform lobe.
static const float fiber_pi = 3.14159265358979323846;
public static const uint fiber_lobe_count = 4u;

public struct FiberMaterial
{
    public float3 absorption;
    public float beta_m;
    public float beta_n;
    public float alpha_degrees;
};

public struct FiberContext
{
    public float4 sin_theta_o;
    public float4 cos_theta_o;
    public float4 variance;
    public float4 azimuth;
    public float azimuth_scale;
    public float3 attenuation[fiber_lobe_count];
};

public struct FiberEvaluation
{
    public float3 response;
    public float pdf;
};

float fiber_cosine(float sine)
{
    return sqrt(max(0.0, (1.0 - sine) * (1.0 + sine)));
}

public FiberContext fiber_context(FiberMaterial material, float eta, float3 view)
{
    FiberContext result;
    const float beta_m = clamp(material.beta_m, 0.01, 1.0);
    const float beta_n = clamp(material.beta_n, 0.01, 1.0);
    const float longitudinal_width = beta_m * (0.726 + 0.812 * beta_m) + 3.7 * pow(beta_m, 20.0);
    result.variance = longitudinal_width * longitudinal_width * float4(1.0, 0.25, 4.0, 4.0);
    result.azimuth_scale = 0.626657069 * (beta_n * (0.265 + 1.194 * beta_n) + 5.372 * pow(beta_n, 22.0));

    const float sin_o = clamp(view.x, -1.0, 1.0);
    const float cos_o = length(view.yz);
    // The true radial normal is local Z and +Y is cross(normal, tangent).
    // Relative to PBRT's ray-facing ribbon, the radial normal has offset h.
    const float h = clamp(-view.y / max(cos_o, 1.0e-8), -1.0, 1.0);
    const float gamma_o = asin(h);
    const float cos_incident = cos_o * fiber_cosine(h);
    const float sin_refracted = fiber_cosine(cos_incident) / eta;
    float reflection = 1.0;
    float gamma_t = 0.0;
    float3 through = 0.0;
    if (eta == 1.0 || sin_refracted < 1.0)
    {
        const float cos_refracted = fiber_cosine(sin_refracted);
        const float s = (cos_incident - eta * cos_refracted) / max(cos_incident + eta * cos_refracted, 1.0e-8);
        const float p = (eta * cos_incident - cos_refracted) / max(eta * cos_incident + cos_refracted, 1.0e-8);
        reflection = eta == 1.0 ? 0.0 : saturate(0.5 * (s * s + p * p));
        const float cos_t = fiber_cosine(sin_o / eta);
        const float sin_gamma_t = eta == 1.0 ? h : clamp(h * cos_o / max(eta * cos_t, 1.0e-8), -1.0, 1.0);
        gamma_t = asin(sin_gamma_t);
        // PBRT normalizes absorption to the unit-radius cross section.
        const float chord = 2.0 * fiber_cosine(sin_gamma_t) / max(cos_t, 1.0e-8);
        through = exp(-material.absorption * chord);
    }

    result.attenuation[0] = reflection;
    result.attenuation[1] = (1.0 - reflection) * (1.0 - reflection) * through;
    const float3 internal_reflection = reflection * through;
    result.attenuation[2] = result.attenuation[1] * internal_reflection;
    result.attenuation[3] = result.attenuation[2] * internal_reflection /
            max(1.0 - internal_reflection, 1.0e-8);

    const float4 rotation = radians(material.alpha_degrees) * float4(-2.0, 1.0, 4.0, 0.0);
    result.sin_theta_o = sin_o * cos(rotation) + cos_o * sin(rotation);
    result.cos_theta_o = abs(cos_o * cos(rotation) - sin_o * sin(rotation));
    const float phi_o = cos_o > 0.0 ? atan2(view.z, view.y) : 0.0;
    result.azimuth = phi_o - 2.0 * gamma_o + (fiber_pi + 2.0 * gamma_t) * float4(0.0, 1.0, 2.0, 0.0);
    return result;
}

// Scaled modified Bessel I0. Use its convergent power series for small
// arguments and its asymptotic expansion when the series would overflow.
float fiber_scaled_bessel(float x)
{
    if (x < 12.0)
    {
        const float x2 = 0.25 * x * x;
        float term = 1.0;
        float sum = term;
        [unroll] for (uint k = 1u; k <= 16u; ++k)
        {
            term *= x2 / float(k * k);
            sum += term;
        }
        return exp(-x) * sum;
    }
    const float inverse = rcp(x);
    return rsqrt(2.0 * fiber_pi * x) * (1.0 + inverse *
            (0.125 + inverse * (0.0703125 + inverse * (0.0732421875 + inverse * 0.1121520996))));
}

float fiber_longitudinal(FiberContext context, uint lobe, float sin_i, float cos_i)
{
    const float cos_o = context.cos_theta_o[lobe];
    const float sin_o = context.sin_theta_o[lobe];
    const float variance = context.variance[lobe];
    // The squared distance to the specular direction avoids cancellation
    // of three nearly equal terms at small variance.
    const float2 delta = float2(sin_i + sin_o, cos_i - cos_o);
    return exp(-0.5 * dot(delta, delta) / variance) * fiber_scaled_bessel(cos_i * cos_o / variance) /
            (variance * (1.0 - exp(-2.0 / variance)));
}

float fiber_azimuth_normalization(float scale)
{
    const float edge = exp(-fiber_pi / scale);
    return (1.0 - edge) / (1.0 + edge);
}

float fiber_azimuth(FiberContext context, uint lobe, float phi_i)
{
    if (lobe == 3u)
    {
        return 0.5 / fiber_pi;
    }
    const float turns = (phi_i - context.azimuth[lobe]) / (2.0 * fiber_pi);
    const float difference = 2.0 * fiber_pi * (frac(turns + 0.5) - 0.5);
    const float scale = context.azimuth_scale;
    const float e = exp(-abs(difference) / scale);
    return e / (scale * (1.0 + e) * (1.0 + e) * fiber_azimuth_normalization(scale));
}

float4 fiber_probabilities(FiberContext context)
{
    const float3 luma = float3(0.2126, 0.7152, 0.0722);
    const float4 weights = float4(dot(context.attenuation[0], luma), dot(context.attenuation[1], luma),
            dot(context.attenuation[2], luma), dot(context.attenuation[3], luma));
    const float sum = dot(weights, float4(1.0));
    return sum > 0.0 ? weights / sum : float4(0.0);
}

public FiberEvaluation fiber_evaluate(FiberContext context, float3 outgoing)
{
    const float cos_i = length(outgoing.yz);
    const float phi_i = cos_i > 0.0 ? atan2(outgoing.z, outgoing.y) : 0.0;
    const float4 probabilities = fiber_probabilities(context);
    FiberEvaluation result = {};
    [unroll] for (uint lobe = 0u; lobe < fiber_lobe_count; ++lobe)
    {
        const float density = fiber_longitudinal(context, lobe, outgoing.x, cos_i) * fiber_azimuth(context, lobe, phi_i);
        result.response += density * context.attenuation[lobe];
        result.pdf += density * probabilities[lobe];
    }
    // The renderer consumes f * |cos(theta)|. PBRT's 1/|cos(theta)| in f
    // cancels before evaluating, including directions tangent to the ribbon.
    return result;
}

float3 fiber_direction(float sine, float phi)
{
    return float3(sine, fiber_cosine(sine) * float2(cos(phi), sin(phi)));
}

public float3 fiber_lobe_direction(FiberContext context, uint lobe)
{
    return fiber_direction(-context.sin_theta_o[lobe], context.azimuth[lobe]);
}

public float3 fiber_sample(FiberContext context, float choice, float2 xi)
{
    const float4 probabilities = fiber_probabilities(context);
    uint lobe = 0u;
    [unroll] for (uint i = 0u; i < fiber_lobe_count - 1u; ++i)
    {
        if (lobe == i && choice >= probabilities[i])
        {
            choice -= probabilities[i];
            ++lobe;
        }
    }
    const float azimuth_u = clamp(choice / max(probabilities[lobe], 1.0e-20), 1.0e-7, 1.0 - 1.0e-7);
    const float variance = context.variance[lobe];
    const float cosine = clamp(1.0 + variance * log(max(xi.x, 1.0e-7) +
            (1.0 - xi.x) * exp(-2.0 / variance)), -1.0, 1.0);
    const float sine = fiber_cosine(cosine);
    const float sin_i = clamp(-cosine * context.sin_theta_o[lobe] +
            sine * cos(2.0 * fiber_pi * xi.y) * context.cos_theta_o[lobe], -1.0, 1.0);
    if (lobe == 3u)
    {
        return fiber_direction(sin_i, 2.0 * fiber_pi * azimuth_u);
    }
    const float normalization = fiber_azimuth_normalization(context.azimuth_scale);
    const float cdf = clamp(lerp(0.5 * (1.0 - normalization), 0.5 * (1.0 + normalization), azimuth_u),
            1.0e-7, 1.0 - 1.0e-7);
    return fiber_direction(sin_i, context.azimuth[lobe] + context.azimuth_scale * log(cdf / (1.0 - cdf)));
}
