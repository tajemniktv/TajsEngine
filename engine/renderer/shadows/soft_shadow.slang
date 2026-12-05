import frame.frame_data;
import frame.raster_surface;
import materials.surface_eval;

cbuffer ShadowFilter : register(b1)
{
    float filter_scale;
};

float depth_gap(float3 receiver, float2 gradient, int2 size, int2 tap)
{
    // A single map has no fallback cascade. Untouched coverage is lit.
    if (any(tap < 0) || any(tap >= size))
    {
        return -1.0;
    }
    const float2 texel_center =(float2(tap) + 0.5) / size;
    const float adjusted_depth = receiver.z + dot(gradient, texel_center - receiver.xy);
    const float comparison_depth =
    (adjusted_depth > 0.0 && adjusted_depth <= 1.0) ? adjusted_depth : receiver.z;
    return comparison_depth - pass_input.Load(int3(tap, 0)).r;
}

float SoftVisibility(Surface input, bool front_face : SV_IsFrontFace) : SV_Target
{
    require_coverage(input, front_face);
    const float3 normal = material_geometric_normal(input, front_face);
    const float facing = saturate(dot(normal, direction_to_light.xyz));
    if (facing == 0.0)
    {
        return 0.0;
    }

    uint width, height;
    pass_input.GetDimensions(width, height);
    const int2 size = int2(width, height);

    // The standalone light camera is orthographic. Each xyz column is a
    // world-space projection axis scaled by its change in clip units per meter.
    const float3 clip_x = float3(light_view_projection[0] [0], light_view_projection[1] [0],
            light_view_projection[2] [0]);
    const float3 clip_y = float3(light_view_projection[0] [1], light_view_projection[1] [1],
            light_view_projection[2] [1]);
    const float3 clip_z = float3(light_view_projection[0] [2], light_view_projection[1] [2],
            light_view_projection[2] [2]);
    const float3 world_per_clip_x = clip_x / dot(clip_x, clip_x);
    const float3 world_per_clip_y = clip_y / dot(clip_y, clip_y);
    const float3 world_per_depth = clip_z / dot(clip_z, clip_z);
    const float world_texel = 2.0 * length(world_per_clip_x) / float(width);

    const float3 bias = world_texel *(0.6 * direction_to_light.xyz + 0.45 *(1.0 - facing) * normal);
    const float3 clip = mul(float4(input.world + bias, 1.0), light_view_projection).xyz;
    const float3 receiver = float3(clip.xy * float2(0.5, -0.5) + 0.5, clip.z);
    if (any(receiver < 0.0) || any(receiver >= 1.0))
    {
        return 1.0;
    }

    // The projected receiver plane has linear depth in shadow-map UV space.
    // Evaluate it at each sampled texel center even when the penumbra is wide.
    const float2 tangent_plane = float2(dot(normal, world_per_clip_x), -dot(normal,
                    world_per_clip_y));
    const float depth_plane = dot(normal, world_per_depth);
    float2 gradient = 0.0;
    if (abs(depth_plane) > 1e-4 * max(abs(tangent_plane.x), abs(tangent_plane.y)))
    {
        gradient = -2.0 * tangent_plane / depth_plane;
    }

    // Adapt the PCSS blocker search to a directional emitter. A small angular
    // radius gives a world-space penumbra proportional to blocker separation.
    const float emitter_tan_half_angle =
    0.0262 * filter_scale; // Approximately 1.5 degrees at the default scale.
    const float max_radius_texels = 8.0;
    const float radius_per_depth = emitter_tan_half_angle * length(world_per_depth) / world_texel;
    const float search_step = clamp(receiver.z * radius_per_depth, 2.0, max_radius_texels) * 0.5;
    const float2 pixel = receiver.xy * size;
    float blocker_gap = 0.0;
    uint blockers = 0;
    [unroll] for (int y = -2; y <= 2; ++y)
    {
        [unroll] for (int x = -2; x <= 2; ++x)
        {
            const int2 tap = int2(floor(pixel + float2(x, y) * search_step));
            const float gap = depth_gap(receiver, gradient, size, tap);
            if (gap > 0.0)
            {
                blocker_gap += gap;
                ++blockers;
            }
        }
    }
    if (blockers == 0)
    {
        return 1.0;
    }

    const float filter_step = clamp(blocker_gap * radius_per_depth / float(blockers), 1.0,
            max_radius_texels) * 0.5;
    float visibility = 0.0;
    [unroll] for (int y = -2; y <= 2; ++y)
    {
        [unroll] for (int x = -2; x <= 2; ++x)
        {
            const int2 tap = int2(floor(pixel + float2(x, y) * filter_step));
            visibility += depth_gap(receiver, gradient, size, tap) <= 0.0 ? 1.0 : 0.0;
        }
    }
    return visibility / 25.0;
}
