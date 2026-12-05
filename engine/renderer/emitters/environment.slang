module environment;

import frame.frame_data;

Texture2D<float4> environment_texture : register(t120);
SamplerState environment_sampler : register(s10);

float2 environment_uv(float3 direction)
{
    const float cos_yaw = environment_controls.x;
    const float sin_yaw = environment_controls.y;
    const float3 rotated = float3(cos_yaw * direction.x - sin_yaw * direction.z,
            direction.y, sin_yaw * direction.x + cos_yaw * direction.z);
    const float longitude = atan2(rotated.x, -rotated.z);
    const float latitude = acos(clamp(rotated.y, -1.0, 1.0));
    return float2(longitude * 0.15915494309 + 0.5, latitude * 0.31830988618);
}

public float3 environment_radiance(float3 direction)
{
    if (environment_controls.w == 0.0)
    {
        return lerp(float3(0.14, 0.13, 0.12), float3(0.23, 0.28, 0.36), saturate(
                        0.5 + 0.5 * direction.y));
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
