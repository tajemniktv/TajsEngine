import frame.frame_data;
import frame.primary_targets;
import reconstruction.temporal_guides;

Texture2D<float> guide_depth : register(t1);
Texture2D<float4> guide_normal : register(t2);
Texture2D<uint2> guide_entity : register(t124);
Texture2D<uint2> guide_material : register(t139);

cbuffer DenoiseOptions : register(b1)
{
    uint filter_step;
};

float linear_depth(float depth) { return camera_linear_depth(depth); }

float luminance(float3 color)
{
    return dot(color, float3(0.2126, 0.7152, 0.0722));
}

float4 DenoisePath(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    const int2 pixel = int2(position.xy);
    const float4 current = pass_input.Load(int3(pixel, 0));
    if (!all(isfinite(current.rgb)))
    {
        return float4(0.0, 0.0, 0.0, current.a);
    }
    uint width, height;
    pass_input.GetDimensions(width, height);
    const int2 size = int2(width, height);
    const uint2 entity = guide_entity.Load(int3(pixel, 0));
    const uint2 material = guide_material.Load(int3(pixel, 0));
    const float3 albedo = primary_reference_albedo(material);
    const float depth = guide_depth.Load(int3(pixel, 0));
    const bool surface = guide_geometry_depth(depth);
    const float distance = linear_depth(depth);
    const float3 normal = guide_normal.Load(int3(pixel, 0)).xyz;
    const float center_luminance = luminance(current.rgb);

    // Estimate a local scale from the current (raw on pass zero) image. Geometric
    // discontinuities are excluded before they can inflate the color bandwidth.
    float second_moment = 0.0;
    float samples = 0.0;
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            const int2 tap = pixel + int2(x, y);
            if (any(tap < 0) || any(tap >= size) || any(guide_entity.Load(int3(tap, 0)) != entity) ||
                    guide_material.Load(int3(tap, 0)).x != material.x)
            {
                continue;
            }
            const float sample_depth = guide_depth.Load(int3(tap, 0));
            const float3 albedo_difference = primary_reference_albedo(guide_material.Load(int3(tap, 0))) - albedo;
            if (guide_geometry_depth(sample_depth) != surface || (surface &&
                    (abs(linear_depth(sample_depth) - distance) > max(1e-5, 0.02 * distance) ||
                     dot(albedo_difference, albedo_difference) > 0.01)))
            {
                continue;
            }
            const float3 color = pass_input.Load(int3(tap, 0)).rgb;
            if (all(isfinite(color)))
            {
                const float difference = luminance(color) - center_luminance;
                second_moment += difference * difference;
                samples += 1.0;
            }
        }
    }
    const float variance = max(second_moment / max(samples, 1.0), 1e-6 * max(center_luminance * center_luminance, 1e-6));
    float3 sum = current.rgb * 4.0;
    float total_weight = 4.0;
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            if (x == 0 && y == 0)
            {
                continue;
            }
            const int2 tap = pixel + int2(x, y) * int(filter_step);
            if (any(tap < 0) || any(tap >= size) || any(guide_entity.Load(int3(tap, 0)) != entity) ||
                    guide_material.Load(int3(tap, 0)).x != material.x)
            {
                continue;
            }
            const float sample_depth = guide_depth.Load(int3(tap, 0));
            if (guide_geometry_depth(sample_depth) != surface)
            {
                continue;
            }
            const float3 color = pass_input.Load(int3(tap, 0)).rgb;
            if (!all(isfinite(color)))
            {
                continue;
            }
            float geometry_weight = 1.0;
            if (surface)
            {
                const float normal_weight = pow(saturate(dot(normal, guide_normal.Load(int3(tap, 0)).xyz)), 32.0);
                const float depth_scale = max(1e-5, distance * 0.01 * float(filter_step));
                geometry_weight = normal_weight * exp(-abs(linear_depth(sample_depth) - distance) / depth_scale);
            }
            const float difference = luminance(color) - center_luminance;
            const float3 albedo_difference = primary_reference_albedo(guide_material.Load(int3(tap, 0))) - albedo;
            const float albedo_weight = exp(-dot(albedo_difference, albedo_difference) / 0.01);
            const float color_weight = exp(-difference * difference / (4.0 * variance + 1e-12));
            const float kernel = x == 0 || y == 0 ? 2.0 : 1.0;
            const float weight = kernel * geometry_weight * color_weight * albedo_weight;
            sum += color * weight;
            total_weight += weight;
        }
    }
    return float4(max(sum / total_weight, 0.0), current.a);
}
