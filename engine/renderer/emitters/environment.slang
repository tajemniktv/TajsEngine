module environment;

import frame.frame_data;

Texture2D<float4> environment_texture : register(t120);
SamplerState environment_sampler : register(s10);

float3 environment_direction(float3 direction)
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

public float3 environment_radiance(float3 direction)
{
    if (environment_controls.w == 0.0)
    {
        return lerp(float3(0.14, 0.13, 0.12), float3(0.23, 0.28, 0.36), saturate(
                        0.5 + 0.5 * direction.y)) * environment_controls.z;
    }
    return environment_texture.SampleLevel(environment_sampler, environment_uv(direction),
            0).rgb * environment_controls.z;
}

float sky_hash(int2 cell)
{
    uint value = uint(cell.x) * 0x8da6b343u ^ uint(cell.y) * 0xd8163841u;
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    return float(value & 65535u) / 65535.0;
}

float cloud_noise(float2 p)
{
    const int2 cell = int2(floor(p));
    const float2 f = frac(p);
    const float2 weight = f * f * (3.0 - 2.0 * f);
    return lerp(lerp(sky_hash(cell & 255), sky_hash((cell + int2(1, 0)) & 255), weight.x),
                lerp(sky_hash((cell + int2(0, 1)) & 255), sky_hash((cell + 1) & 255), weight.x), weight.y);
}

float cloud_transmittance(float3 direction)
{
    if (sky_cloud_controls.x == 0.0)
    {
        return 1.0;
    }
    // Same spherical cloud layer and noise as the distant-lighting bake.
    const float eye_radius = 6360000.0 + sky_cloud_controls.z;
    const float layer_radius = 6360000.0 + sky_cloud_controls.y;
    const float delta = (sky_cloud_controls.y - sky_cloud_controls.z) * (layer_radius + eye_radius);
    const float projected = eye_radius * direction.y;
    const float projected_squared = projected * projected;
    const float discriminant = projected_squared + delta;
    if (discriminant <= 0.0 || (delta < 0.0 && projected >= 0.0) ||
        (delta >= 0.0 && projected < 0.0 && projected_squared >= sky_cloud_controls.z * (eye_radius + 6360000.0)))
    {
        return 1.0;
    }
    const float root = sqrt(discriminant);
    const float distance = delta < 0.0 ? -delta / (root - projected) :
            (projected > 0.0 ? delta / (projected + root) : root - projected);
    const float2 p = direction.xz * (distance / 1600.0) + sky_cloud_controls.w;
    const float noise = 0.62 * cloud_noise(p) + 0.27 * cloud_noise(2.0 * p + float2(17, 29)) +
            0.11 * cloud_noise(4.0 * p + float2(-11, 7));
    const float density = smoothstep(0.94, 1.06, noise + sky_cloud_controls.x);
    return exp(-4.5 * density / max(0.20, root / layer_radius));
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
public float3 visible_environment_radiance(float3 direction)
{
    const float3 lighting = environment_radiance(direction);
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
    return min(lighting + detail * (any(detail > 0.0) ? cloud_transmittance(local) : 1.0) * environment_controls.z, 65504.0);
}

public float3 filtered_environment(float3 direction, float roughness)
{
    uint width, height, levels;
    environment_texture.GetDimensions(0, width, height, levels);
    const float lod = saturate(roughness) * max(0.0, float(levels) - 1.0);
    return environment_texture.SampleLevel(environment_sampler, environment_uv(direction),
            lod).rgb * environment_controls.z;
}

public float3 environment_diffuse(float3 direction)
{
    if (environment_controls.w < 1.5)
    {
        return environment_controls.w == 0.0 ? environment_radiance(direction) : filtered_environment(direction, 0.85);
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
