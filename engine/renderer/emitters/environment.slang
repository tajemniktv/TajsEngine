module environment;

import frame.frame_data;

Texture2D<float4> environment_texture : register(t120);
Texture2D<float4> environment_lobes : register(t155);
public Texture2D<float4> environment_ggx : register(t154);
public SamplerState environment_sampler : register(s10);

public float3 environment_direction(float3 direction)
{
    const float3 q = environment_rotation.xyz;
    const float3 t = 2.0 * cross(q, direction);
    direction += environment_rotation.w * t + cross(q, t);
    const float cos_yaw = environment_controls.x;
    const float sin_yaw = environment_controls.y;
    return float3(cos_yaw * direction.x - sin_yaw * direction.z,
            direction.y, sin_yaw * direction.x + cos_yaw * direction.z);
}

float2 environment_uv(float3 direction)
{
    const float3 rotated = environment_direction(direction);
    const float longitude = atan2(rotated.x, -rotated.z);
    const float latitude = acos(clamp(rotated.y, -1.0, 1.0));
    return float2(longitude * 0.15915494309 + 0.5, latitude * 0.31830988618);
}

// The live sky uses a quadratic latitude grid to resolve the horizon.
public float2 sky_uv(float3 local)
{
    float y = asin(clamp(local.y, -1.0, 1.0)) * 0.63661977237;
    return float2(atan2(local.x, -local.z) * 0.15915494309 + 0.5,
        0.5 - 0.5 * sign(y) * sqrt(abs(y)));
}

float4 sky_sample(float3 local)
{
    float2 uv = sky_uv(local);
    uv.y = clamp(uv.y * 256.0, 0.5, 255.5) / 320.0;
    return environment_texture.SampleLevel(environment_sampler, uv, 0);
}

float3 sky_lobe(float3 local, float tile)
{
    float2 uv = sky_uv(local);
    // Duplicate the seam columns so filtering never crosses into another lobe.
    uv = float2((tile * 128.0 + 1.0 + 126.0 * uv.x) / 512.0,
        (256.0 + clamp(64.0 * uv.y, 0.5, 63.5)) / 320.0);
    return environment_texture.SampleLevel(environment_sampler, uv, 0).rgb;
}

// The analytic fallback has no mip chain. Roughness blends the
// directional sample toward the spherical mean of the same radiance field.
public float3 hemisphere_radiance(float3 direction, float blur)
{
    const float fraction = lerp(saturate(0.5 + 0.5 * direction.y), 0.5, blur);
    return lerp(float3(0.14, 0.13, 0.12), float3(0.23, 0.28, 0.36), fraction) * environment_controls.z;
}

float3 source_radiance(float3 direction)
{
    if (environment_controls.w == 3.0)
        return sky_sample(environment_direction(direction)).rgb * environment_controls.z;
    if (environment_controls.w == 0.0)
    {
        return hemisphere_radiance(direction, 0.0);
    }
    return environment_texture.SampleLevel(environment_sampler, environment_uv(direction),
            0).rgb * environment_controls.z;
}

public float sky_hash(int2 cell)
{
    uint value = uint(cell.x) * 0x8da6b343u ^ uint(cell.y) * 0xd8163841u;
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    return float(value & 65535u) / 65535.0;
}

float3 visible_stars(float3 direction)
{
    // A hemisphere uses the upper octahedral chart, with no azimuth seam.
    const float2 sample = 240.0 * direction.xz / dot(abs(direction), float3(1.0, 1.0, 1.0));
    const int2 cell = int2(floor(sample));
    if (sky_hash(cell + int2(851, 723)) > 0.018)
    {
        return 0.0;
    }
    const float2 center = 0.34 + 0.32 * float2(sky_hash(cell + int2(31, 57)), sky_hash(cell + int2(103, 163)));
    const float brightness = sky_hash(cell + int2(53, 409));
    const float radius = 0.12 + 0.18 * brightness;
    const float profile = 1.0 - smoothstep(0.0, radius, length(frac(sample) - center));
    const float3 tint = lerp(float3(0.78, 0.87, 1.0), float3(1.0, 0.86, 0.67), sky_hash(cell + int2(73, 71)));
    return profile * lerp(0.015, 0.65, brightness * brightness * brightness) * tint;
}

float3 visible_moon(float3 direction, out float coverage)
{
    coverage = 0.0;
    const float3 moon = sky_moon_direction_phase.xyz;
    const float3 offset = (direction - moon) / 0.0048;
    const float distance = length(offset);
    if (distance >= 1.04 || !any(sky_moon_radiance.rgb > 0.0))
    {
        return 0.0;
    }
    const float3 lunar_normal = offset + moon * sqrt(saturate(1.0 - distance * distance));
    const float3 to_sun = sky_sun_direction.xyz;
    const float3 tangent = to_sun - dot(to_sun, moon) * moon;
    const float lit_cosine = 2.0 * sky_moon_direction_phase.w - 1.0;
    const float3 lunar_light = moon * lit_cosine + tangent *
            sqrt(saturate(1.0 - lit_cosine * lit_cosine) / max(1e-8, dot(tangent, tangent)));
    const float lit = saturate(dot(lunar_normal, lunar_light));
    coverage = 1.0 - smoothstep(0.93, 1.04, distance);
    return sky_moon_radiance.rgb * (0.008 + lit) * coverage;
}

// Camera-only sky details are excluded from diffuse lighting, reflection
// filtering, probe rays and secondary path misses.
public float3 environment_radiance(float3 direction)
{
    if (!environment_lighting_enabled())
        return 0.0;
    return source_radiance(direction);
}

public float3 visible_environment_radiance(float3 direction)
{
    if (!visible_background_enabled())
        return 0.0;
    const float3 lighting = source_radiance(direction);
    if (sky_night_controls.z == 0.0 || environment_controls.z == 0.0)
    {
        return lighting;
    }
    const float3 local = environment_direction(direction);
    const float horizon = -sqrt(sky_cloud_controls.z * (12720000.0 + sky_cloud_controls.z)) / (6360000.0 + sky_cloud_controls.z);
    if (local.y < horizon)
    {
        return lighting;
    }
    const float solar_distance = length(direction - sky_sun_direction.xyz);
    const float solar_disc = 1.0 - smoothstep(0.0042, 0.0051, solar_distance);
    float moon_coverage;
    float3 detail = sky_sun_radiance.rgb * solar_disc + visible_moon(direction, moon_coverage);
    const float starlight = sky_night_controls.x * sky_night_controls.y * sky_night_controls.w *
            (1.0 - moon_coverage) * smoothstep(0.0, 0.10, local.y - horizon);
    if (starlight > 0.0)
    {
        detail += starlight * visible_stars(local);
    }
    // Keep a bright procedural disc finite in the scene's RGBA16F color target.
    return min(lighting + detail * (any(detail > 0.0) ? sky_sample(local).a : 1.0) * environment_controls.z, 65504.0);
}

// Eight increasing roughness levels followed by the Lambertian response.
// Longitude wraps. Clamp latitude to texel centers within a single strip.
float3 hdr_lobe(float2 uv, float strip, uint peaks)
{
    uv.y = (strip * 64.0 + clamp(uv.y * 64.0, 0.5, 63.5)) / (576.0 + float(peaks != 0));
    return environment_lobes.SampleLevel(environment_sampler, uv, 0).rgb;
}

// High-frequency incident flux is stored separately from the filtered
// remainder. Evaluate the normalized lobe at native source directions.
float3 hdr_peaks(float3 local, uint count, float roughness)
{
    if (count == 0u)
        return 0.0;
    float3 sum = 0.0;
    float a2 = roughness * roughness;
    a2 *= a2;
    [loop] for (uint i = 0; i < count; ++i)
    {
        float3 axis = normalize(environment_lobes.Load(int3(2u * i, 576, 0)).xyz);
        float4 encoded = environment_lobes.Load(int3(2u * i + 1u, 576, 0));
        float mu = saturate(dot(local, axis));
        float d = 0.5 * ((1.0 - mu) + a2 * (1.0 + mu));
        float g = 2.0 * mu / (mu + sqrt(a2 + (1.0 - a2) * mu * mu));
        float weight = a2 * g / (4.0 * d * d);
        sum += encoded.rgb * (exp2(encoded.a) * weight);
    }
    uint width, height;
    environment_ggx.GetDimensions(width, height);
    float2 size = float2(width, height);
    float2 uv = (float2(1.0, roughness) * (size - 1.0) + 0.5) / size;
    float2 response = environment_ggx.SampleLevel(environment_sampler, uv, 0).rg;
    return sum * (0.31830988618 / (response.x + response.y));
}

public float3 filtered_environment(float3 direction, float roughness)
{
    if (!environment_lighting_enabled())
        return 0.0;
    if (environment_controls.w == 3.0)
    {
        float3 local = environment_direction(direction);
        float level = saturate(roughness) * 3.0;
        float slot = min(floor(level), 2.0);
        float3 lower = slot == 0 ? sky_sample(local).rgb : sky_lobe(local, slot - 1.0);
        return lerp(lower, sky_lobe(local, slot), level - slot) * environment_controls.z;
    }
    if (environment_controls.w == 1.0)
    {
        const float2 uv = environment_uv(direction);
        float level = saturate(roughness) * 8.0;
        const float slot = min(floor(level), 7.0);
        // Keep the minimum-width lobe at source resolution.
        if (slot == 0.0)
            level = saturate((roughness - 0.045) / (0.125 - 0.045));
        const uint count = uint(environment_irradiance[0].w);
        const float3 lower = slot == 0.0 ? environment_texture.SampleLevel(environment_sampler, uv, 0).rgb :
            hdr_lobe(uv, slot - 1.0, count);
        const float3 peaks = hdr_peaks(environment_direction(direction), count, clamp(roughness, 0.125, 1.0));
        return (lerp(lower, hdr_lobe(uv, slot, count), level - slot) + saturate(level) * peaks) * environment_controls.z;
    }
    uint width, height, levels;
    environment_texture.GetDimensions(0, width, height, levels);
    const float lod = saturate(roughness) * max(0.0, float(levels) - 1.0);
    return environment_texture.SampleLevel(environment_sampler, environment_uv(direction),
            lod).rgb * environment_controls.z;
}

public float3 environment_diffuse(float3 direction)
{
    if (!environment_lighting_enabled())
        return 0.0;
    if (environment_controls.w == 3.0)
        return sky_lobe(environment_direction(direction), 3.0) * environment_controls.z;
    if (environment_controls.w < 1.5)
    {
        // For L(w) = A + B*w.y, irradiance / pi is A + (2/3)*B*N.y.
        if (environment_controls.w == 0.0)
            return hemisphere_radiance(direction, 1.0 / 3.0);
        uint count = uint(environment_irradiance[0].w);
        return hdr_lobe(environment_uv(direction), 8.0, count) * environment_controls.z;
    }
    float3 d = normalize(environment_direction(direction));
    d.z = -d.z; // Stored glTF SH coefficients use the source right-handed frame.
    const float basis[9] = {
        0.2820947918, -0.4886025119 * d.y, 0.4886025119 * d.z, -0.4886025119 * d.x,
        1.0925484306 * d.x * d.y, -1.0925484306 * d.y * d.z,
        0.3153915653 * (3.0 * d.z * d.z - 1.0), -1.0925484306 * d.x * d.z,
        0.5462742153 * (d.x * d.x - d.y * d.y)
    };
    float3 irradiance = 0.0;
    [unroll] for (uint index = 0; index < 9; ++index)
    {
        irradiance += environment_irradiance[index].rgb * basis[index];
    }
    return max(0.0, irradiance) * (0.31830988618 * environment_controls.z);
}
