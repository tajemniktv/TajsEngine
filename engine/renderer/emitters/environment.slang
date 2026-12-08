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
