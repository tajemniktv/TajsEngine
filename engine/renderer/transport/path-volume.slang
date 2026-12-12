module path_volume;

import materials.pbr;

public struct PathVolumeSample
{
    public float distance;
    public float3 weight;
    public bool scattered;
};

public float3 path_volume_extinction(float3 attenuation_color, float attenuation_distance)
{
    if (attenuation_distance <= 0.0)
    {
        return 0.0;
    }
    // Pure absorption retains its exact legacy black-channel rule. Participating
    // media use a finite optical-density floor so their collision estimator can
    // sample an otherwise zero-distance event without infinity / infinity.
    return min(-log(clamp(attenuation_color, 1.0e-30, 1.0)) / max(attenuation_distance, 1.0e-30), 1.0e30);
}

public float3 path_scattering_albedo(float3 multiscatter_color, float strength, float g)
{
    const float3 rho = saturate(multiscatter_color * strength);
    const float3 s = clamp(4.09712 + 4.20863 * rho - sqrt(9.59217 + 41.6808 * rho + 17.7126 * rho * rho), 0.0, 1.0);
    const float3 squared = s * s;
    // The fitted polynomial's black endpoint is not exactly one in float32.
    // Preserve zero scattering exactly, including strength=0 and black channels.
    return select(rho > 0.0, saturate((1.0 - squared) / max(1.0 - g * squared, 1.0e-20)), 0.0);
}

// RGB-channel mixture distance sampling. Both collision and surface survival
// divide by the actual mixture density, preserving colored extinction. An
// already selected dispersion band uses that band's conditional distribution.
public float path_sample_optical_distance(float3 extinction, float channel_choice, float distance_choice, int active_channel)
{
    const uint channel = active_channel >= 0 ? uint(active_channel) : min(uint(channel_choice * 3.0), 2u);
    return extinction[channel] > 0.0 ?
            -log(max(1.0 - distance_choice, 5.96046448e-8)) / extinction[channel] : 3.402823466e38;
}

public PathVolumeSample path_sample_volume(float3 extinction, float3 scattering_albedo,
        float maximum, float channel_choice, float distance_choice, int active_channel = -1)
{
    const uint channel = active_channel >= 0 ? uint(active_channel) : min(uint(channel_choice * 3.0), 2u);
    const float sampled = path_sample_optical_distance(extinction, channel_choice, distance_choice, active_channel);
    PathVolumeSample result;
    result.scattered = sampled < maximum;
    result.distance = min(sampled, maximum);
    const float3 transmittance = exp(-extinction * result.distance);
    const float3 proposal = result.scattered ? transmittance * extinction : transmittance;
    const float density = active_channel >= 0 ? proposal[channel] : dot(proposal, float3(1.0 / 3.0));
    const float3 numerator = result.scattered ? proposal * scattering_albedo : transmittance;
    result.weight = density > 0.0 ? numerator / density : float3(0.0);
    if (active_channel >= 0)
    {
        // Inactive dispersion channels already have zero throughput. Avoid
        // huge irrelevant ratios, and therefore a later 0 * infinity.
        result.weight = 0.0;
        result.weight[channel] = density > 0.0 ? numerator[channel] / density : 0.0;
    }
    return result;
}

// Incident and outgoing point along travel. This is equivalent to Khronos'
// outward-view convention with its plus sign before 2*g*dot(view,outgoing).
public float path_hg_phase(float3 incident, float3 outgoing, float g)
{
    const float cosine = clamp(dot(incident, outgoing), -1.0, 1.0);
    const float same = 1.0 - g;
    const float opposite = 1.0 + g;
    const float denominator = g >= 0.0 ? same * same + 2.0 * g * (1.0 - cosine) :
            opposite * opposite - 2.0 * g * (1.0 + cosine);
    return (same * opposite) / (4.0 * pbr_pi * denominator * sqrt(denominator));
}

public float3 path_sample_hg(float3 incident, float g, float2 xi)
{
    // Algebraically expanded inverse CDF avoids subtracting nearly equal
    // values and dividing by g at the isotropic endpoint. No approximate
    // uniform branch is paired with a different nonuniform phase density.
    const float k = 2.0 * xi.x - 1.0;
    const float g2 = g * g;
    const float denominator = 1.0 + g * k;
    const float numerator = k + 0.5 * g * (3.0 + k * k) + g2 * k + 0.5 * g2 * g * (k * k - 1.0);
    float cosine = numerator / (denominator * denominator);
    if (abs(g) > 0.01)
    {
        // At |g| close to one the expanded numerator cancels near a CDF
        // endpoint. A convex sum retains both tiny positive endpoint values.
        const float cdf_denominator = (1.0 - g) * (1.0 - xi.x) + (1.0 + g) * xi.x;
        const float ratio = ((1.0 - g) * (1.0 + g)) / cdf_denominator;
        cosine = (1.0 + g2 - ratio * ratio) / (2.0 * g);
    }
    cosine = clamp(cosine, -1.0, 1.0);
    const float radius = sqrt(max(0.0, (1.0 - cosine) * (1.0 + cosine)));
    const float phi = 2.0 * pbr_pi * xi.y;
    const float3 tangent = pbr_reference_tangent(incident);
    return normalize(incident * cosine + radius * (cos(phi) * tangent + sin(phi) * cross(incident, tangent)));
}
