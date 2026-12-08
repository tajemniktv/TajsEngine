import frame.frame_data;

Texture2D<float> current_depth : register(t1);
Texture2D<float4> previous_color : register(t2);
Texture2D<uint4> previous_surface : register(t3);
Texture2D<uint2> current_entity : register(t124);
Texture2D<float4> current_motion : register(t127);

struct TemporalTargets
{
    float4 color : SV_Target0;
    uint4 surface : SV_Target1;
};

bool geometry_depth(float depth)
{
    return depth >= 0.0 && depth < 1.0;
}

float device_depth_tolerance(float4x4 camera, float depth)
{
    // For d = A + B / view_z, (A - d) converts a relative view-depth tolerance to device depth.
    // Jitter changes x/y projection without changing the z/w relationship.
    const float3 clip_z = float3(camera[0] [2], camera[1] [2], camera[2] [2]);
    const float3 clip_w = float3(camera[0] [3], camera[1] [3], camera[2] [3]);
    const float scale = dot(clip_w, clip_w);
    if (scale <= 1e-6)
    {
        return 0.002; // Orthographic depth is linear.
    }
    const float projection_a = dot(clip_z, clip_w) / scale;
    return max(5e-7, 0.02 *(projection_a - depth));
}

TemporalTargets TemporalResolve(float4 position : SV_Position, float2 uv : TEXCOORD0)
{
    const int2 pixel = int2(position.xy);
    TemporalTargets output;
    output.color = pass_input.Load(int3(pixel, 0));
    const float depth = current_depth.Load(int3(pixel, 0));
    const uint2 entity = current_entity.Load(int3(pixel, 0));
    output.surface = uint4(asuint(depth), entity, asuint(saturate(output.color.a)));
    if (!(temporal_controls.x > 0.0) || !geometry_depth(depth) ||
            !any(entity != 0u) || !all(isfinite(output.color.rgb)) || output.color.a > 0.0)
    {
        return output;
    }

    const float4 motion = current_motion.Load(int3(pixel, 0));
    const float2 reprojection = uv + motion.xy;
    if (!(motion.w > 0.0) || !all(isfinite(motion)) || !geometry_depth(motion.z) ||
            any(reprojection < 0.0) || any(reprojection >= 1.0))
    {
        return output;
    }

    uint width, height, history_width, history_height;
    pass_input.GetDimensions(width, height);
    previous_color.GetDimensions(history_width, history_height);
    if (history_width != width || history_height != height)
    {
        return output;
    }
    const int2 size = int2(width, height);
    const float2 previous_pixel = reprojection * float2(size) - 0.5;
    const int2 base = int2(floor(previous_pixel));
    const float2 fraction = frac(previous_pixel);
    const float tolerance = device_depth_tolerance(previous_view_projection, motion.z);

    float3 history = 0.0;
    float coverage = 0.0;
    // Reject individual bilinear taps before filtering color, so a newly exposed edge cannot borrow its old occluder.
    [unroll] for (int y = 0; y < 2; ++y)
    {
        [unroll] for (int x = 0; x < 2; ++x)
        {
            const int2 tap = base + int2(x, y);
            const float weight =
            (x != 0 ? fraction.x : 1.0 - fraction.x) *(y != 0 ? fraction.y : 1.0 - fraction.y);
            if (weight <= 0.0 || any(tap < 0) || any(tap >= size))
            {
                continue;
            }
            const uint4 surface = previous_surface.Load(int3(tap, 0));
            const float tap_depth = asfloat(surface.x);
            if (any(surface.yz != entity) || asfloat(surface.w) > 0.0 || !geometry_depth(tap_depth) || abs(
                            tap_depth - motion.z) > tolerance)
            {
                continue;
            }
            const float3 color = previous_color.Load(int3(tap, 0)).rgb;
            if (all(isfinite(color)))
            {
                history += weight * color;
                coverage += weight;
            }
        }
    }
    if (coverage <= 1e-4)
    {
        return output;
    }
    history /= coverage;

    float3 minimum = output.color.rgb;
    float3 maximum = output.color.rgb;
    const float neighbor_tolerance = 2.0 * device_depth_tolerance(view_projection, depth);
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            if (x == 0 && y == 0)
            {
                continue;
            }
            const int2 tap = pixel + int2(x, y);
            if (any(tap < 0) || any(tap >= size))
            {
                continue;
            }
            const float tap_depth = current_depth.Load(int3(tap, 0));
            if (any(current_entity.Load(int3(tap, 0)) != entity) ||
                    !geometry_depth(tap_depth) || abs(tap_depth - depth) > neighbor_tolerance)
            {
                continue;
            }
            const float4 neighbor = pass_input.Load(int3(tap, 0));
            const float3 color = neighbor.rgb;
            if (neighbor.a == 0.0 && all(isfinite(color)))
            {
                minimum = min(minimum, color);
                maximum = max(maximum, color);
            }
        }
    }
    const float movement = length((reprojection - uv) * float2(size));
    const float history_weight = coverage * lerp(0.90, 0.25, smoothstep(1.0, 16.0, movement));
    output.color.rgb = lerp(output.color.rgb, clamp(history, minimum, maximum), history_weight);
    return output;
}
