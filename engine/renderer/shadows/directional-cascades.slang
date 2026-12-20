module directional_cascades;

import frame.frame_data;

struct DirectionalCascade
{
    row_major float4x4 view_projection;
    float4 distances;
    float4 view;
};

Texture2DArray<float> directional_maps : register(t129);
StructuredBuffer<DirectionalCascade> cascade_metadata : register(t130);

float cascade_depth_gap(uint cascade, float3 receiver, float4 plane, int2 tap, out float2 depths)
{
    depths = float2(0.0);
    const float extent = rcp(cascade_metadata[cascade].view.w);
    if (any(tap < 0) || any(tap >= int(extent)))
    {
        return -1.0;
    }
    const float2 center = (float2(tap) + 0.5) / extent;
    const float2 offset = center - receiver.xy;
    const float delta = dot(plane.xy, offset);
    // Extrapolating one face across a concave edge falsely classifies the
    // adjacent face as a blocker. Bound the depth uncertainty by the distance
    // along the plane and the estimated bend. Flat receivers keep exact PCF.
    const float allowance = plane.w * length(float3(offset * plane.z, delta));
    const float depth = receiver.z + delta - allowance;
    if (cascade >= 4u)
    {
        const uint page = cascade - 4u;
        const int2 origin = int2(page & 1u, page >> 1u) * 512;
        depths = float2(depth, directional_maps.Load(int4(tap + origin, 4, 0)));
    }
    else
        depths = float2(depth, directional_maps.Load(int4(tap, int(cascade), 0)));
    return depths.x - depths.y;
}

float cascade_depth_gap(uint cascade, float3 receiver, float4 plane, int2 tap)
{
    float2 unused;
    return cascade_depth_gap(cascade, receiver, plane, tap, unused);
}

float cascade_visibility(uint index, float3 world, float3 normal, uint filter_mode, float filter_scale, float bend, out bool inside,
        out float4 comparison, out float3 bias)
{
    comparison = float4(0.0);
    const DirectionalCascade cascade = cascade_metadata[index];
    const float extent = rcp(cascade.view.w);
    const float facing = saturate(dot(normal, direction_to_light.xyz));
    bias = cascade.distances.z * (0.3 * direction_to_light.xyz + 0.25 * (1.0 - facing) * normal);
    const float3 projected = mul(float4(world + bias, 1.0), cascade.view_projection).xyz;
    const float3 receiver = float3(projected.xy * float2(0.5, -0.5) + 0.5, projected.z);
    inside = all(receiver >= 0.0) && all(receiver <= 1.0);
    if (index >= 4u)
    {
        // The fit includes sixteen border texels. PCSS blocker and filter
        // taps both reach at most 8 texels. A wider PCF setting must also
        // fit as a whole; never pair a fine center with stale border taps.
        const float reach = filter_mode == 1u ? ceil(abs(filter_scale) * 2.0) + 1.0 : 9.0;
        const float guard = max(16.0, reach);
        const float2 texel = receiver.xy * extent;
        inside = inside && all(texel >= guard) && all(texel < extent - guard);
    }
    if (!inside)
    {
        return 1.0;
    }
    const float3 clip_x = float3(cascade.view_projection[0][0], cascade.view_projection[1][0], cascade.view_projection[2][0]);
    const float3 clip_y = float3(cascade.view_projection[0][1], cascade.view_projection[1][1], cascade.view_projection[2][1]);
    const float3 clip_z = float3(cascade.view_projection[0][2], cascade.view_projection[1][2], cascade.view_projection[2][2]);
    const float3 world_x = clip_x / dot(clip_x, clip_x);
    const float3 world_y = clip_y / dot(clip_y, clip_y);
    const float3 world_z = clip_z / dot(clip_z, clip_z);
    const float2 plane_xy = float2(dot(normal, world_x), -dot(normal, world_y));
    const float plane_z = dot(normal, world_z);
    const float2 gradient = abs(plane_z) > 1e-4 * max(abs(plane_xy.x), abs(plane_xy.y)) ? -2.0 * plane_xy / plane_z : float2(0.0);
    const float4 plane = float4(gradient, extent * cascade.distances.z / cascade.distances.w,
            bend / max(facing, 0.1));
    const float2 pixel = receiver.xy * extent;
    if (filter_mode == 0u)
    {
        float2 depths;
        const float gap = cascade_depth_gap(index, receiver, plane, int2(pixel), depths);
        // Biased projection, plane-corrected comparison, stored depth and valid tap.
        comparison = float4(receiver.z, depths, all(int2(pixel) < int(extent)) ? 1.0 : 0.0);
        return gap <= 0.0 ? 1.0 : 0.0;
    }
    // A circular footprint on the receiver projects to an ellipse in
    // shadow texels. Its short axis follows the projected normal and
    // contracts by |N.L|. I - n n^T / (1 + |N.L|) also handles flat
    // receivers without normalizing a zero projected normal.
    const float2 n = float2(dot(normal,normalize(clip_x)), -dot(normal,normalize(clip_y)));
    const float2 contraction = n / (1.0 + facing);
    float step = filter_scale;
    if (filter_mode == 2u)
    {
        // Directional PCSS: blocker/receiver separation determines the world-space penumbra.
        const float radius_per_depth = 0.0262 * filter_scale * cascade.distances.w / cascade.distances.z;
        const float search_step = clamp(receiver.z * radius_per_depth, 2.0, 8.0) * 0.5;
        float blocker_gap = 0.0;
        uint blockers = 0u;
        [unroll] for (int y = -2; y <= 2; ++y)
        {
            [unroll] for (int x = -2; x <= 2; ++x)
            {
                const float gap = cascade_depth_gap(index, receiver, plane, int2(floor(pixel + float2(x, y) * search_step)));
                if (gap > 0.0)
                {
                    blocker_gap += gap;
                    ++blockers;
                }
            }
        }
        if (blockers == 0u)
        {
            return 1.0;
        }
        step = clamp(blocker_gap * radius_per_depth / float(blockers), 1.0, 8.0) * 0.5;
    }
    float visibility = 0.0;
    [unroll] for (int y = -2; y <= 2; ++y)
    {
        [unroll] for (int x = -2; x <= 2; ++x)
        {
            const float2 disk = float2(x,y) * step;
            const int2 tap = int2(floor(pixel + (disk - contraction * dot(n,disk))));
            visibility += cascade_depth_gap(index, receiver, plane, tap) <= 0.0 ? 1.0 : 0.0;
        }
    }
    return visibility / 25.0;
}

public float directional_visibility(float3 world, float3 normal, uint filter_mode, float filter_scale, float bend,
        out bool covered, out uint region, out float next_weight, out float4 comparison, out float3 bias)
{
    region = 0xffffffffu;
    next_weight = 0.0;
    const float depth = dot(world - camera_position.xyz, cascade_metadata[0].view.xyz);
    uint index = 0u;
    [unroll] for (uint candidate = 0u; candidate < 3u; ++candidate)
    {
        index += depth > cascade_metadata[candidate].distances.y ? 1u : 0u;
    }
    if ((composable_controls & 8u) != 0u)
    {
        [loop] for (uint page = 4u; page < 8u; ++page)
        {
            const DirectionalCascade detail = cascade_metadata[page];
            if (detail.view.w > 0.0 && detail.distances.z < cascade_metadata[index].distances.z)
            {
                const float fine = cascade_visibility(page, world, normal, filter_mode, filter_scale, bend, covered, comparison, bias);
                if (covered)
                {
                    region = page;
                    return fine;
                }
            }
        }
    }
    float value = cascade_visibility(index, world, normal, filter_mode, filter_scale, bend, covered, comparison, bias);
    if (!covered && index < 3u)
    {
        value = cascade_visibility(++index, world, normal, filter_mode, filter_scale, bend, covered, comparison, bias);
    }
    region = index;
    if (index < 3u)
    {
        const float2 split = cascade_metadata[index].distances.xy;
        const float blend = saturate((depth - lerp(split.x, split.y, 0.9)) / max((split.y - split.x) * 0.1, 1e-10));
        if (blend > 0.0)
        {
            bool inside;
            float4 next_comparison;
            float3 next_bias;
            const float next = cascade_visibility(index + 1u, world, normal, filter_mode, filter_scale, bend, inside, next_comparison, next_bias);
            if (inside)
            {
                if (!covered)
                {
                    comparison = next_comparison;
                    bias = next_bias;
                }
                next_weight = covered ? blend : 0.0;
                region = covered ? index : index + 1u;
                value = covered ? lerp(value, next, blend) : next;
                covered = true;
            }
        }
    }
    return value;
}
