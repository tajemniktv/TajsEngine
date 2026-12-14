module screen_reflection_trace;

import frame.frame_data;

public Texture2D<float> reflection_depth : register(t142);
public Texture2D<float4> reflection_normal_roughness : register(t143);
Texture2D<float4> reflection_geometric_normal : register(t123);

cbuffer ReflectionCamera : register(b1)
{
    row_major float4x4 inverse_view_projection;
};

static const int reflection_steps = 112;

static const float incidence_threshold = 0.03;

bool reflection_pixel_in_bounds(int2 pixel, int2 dimensions)
{
    return all(pixel >= 0) && all(pixel < dimensions);
}

float2 reflection_screen_position(float4 clip, float2 dimensions)
{
    const float2 uv =(clip.xy / clip.w) * float2(0.5, -0.5) + 0.5;
    return uv * dimensions;
}

public bool reflection_surface(int2 pixel, int2 dimensions, out float3 point,
        out float4 normal_roughness)
{
    point = 0.0;
    normal_roughness = 0.0;
    if (!reflection_pixel_in_bounds(pixel, dimensions))
    {
        return false;
    }
    const float depth = reflection_depth.Load(int3(pixel, 0));
    if (!(depth >= 0.0 && depth < 1.0))
    {
        return false;
    }
    const float4 normal_sample = reflection_normal_roughness.Load(int3(pixel, 0));
    const float length_squared = dot(normal_sample.xyz, normal_sample.xyz);
    if (!(length_squared > 1.0e-5))
    {
        return false;
    }
    const float2 uv =(float2(pixel) + 0.5) / float2(dimensions);
    const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 world = mul(float4(ndc, depth, 1.0), inverse_view_projection);
    if (!(world.w > 1.0e-6))
    {
        return false;
    }
    point = world.xyz / world.w;
    normal_roughness = float4(normal_sample.xyz * rsqrt(length_squared), saturate(normal_sample.w));
    return true;
}

float3 reflection_geometric(int2 pixel)
{
    const float3 normal = reflection_geometric_normal.Load(int3(pixel, 0)).xyz;
    const float length_squared = dot(normal, normal);
    return length_squared > 1e-5 ? normal * rsqrt(length_squared) : float3(0.0);
}

public bool reflection_ray(float4 position, int2 dimensions, out float3 receiver, out float3 geometric,
        out float3 direction, out float smoothness)
{
    receiver = 0.0;
    geometric = 0.0;
    direction = 0.0;
    smoothness = 0.0;
    const int2 pixel = int2(position.xy);
    float4 surface;
    if (!reflection_surface(pixel, dimensions, receiver, surface))
    {
        return false;
    }
    smoothness = 1.0 - smoothstep(0.45, 0.8, surface.w);
    if (smoothness <= 0.0 || reflection_distance <= 0.0)
    {
        return false;
    }
    const float4 geometry = reflection_geometric_normal.Load(int3(pixel, 0));
    if (!(dot(geometry.xyz, geometry.xyz) > 1e-5))
    {
        return false;
    }
    geometric = normalize(geometry.xyz);
    receiver = surface_position(position.xy, reflection_depth.Load(int3(pixel, 0)), geometry);
    const float3 view = surface_view_direction(receiver);
    direction = reflect(-view, surface.xyz);
    return dot(surface.xyz, view) > 0.0 && dot(direction, geometric) > 0.0;
}

float limit_reflection_segment(float4 start, float4 end)
{
    // D3D's homogeneous frustum also has a near plane at z = 0.
    const float distances_start[6] =
    {
        start.w + start.x, start.w - start.x, start.w + start.y, start.w - start.y,
        start.z, start.w - start.z
    };
    const float distances_end[6] =
    {
        end.w + end.x, end.w - end.x, end.w + end.y, end.w - end.y, end.z, end.w - end.z
    };
    float limit = 1.0;
    [unroll]
    for (int plane = 0; plane < 6; ++plane)
    {
        const float from = distances_start[plane];
        const float to = distances_end[plane];
        if (from <= 0.0)
        {
            return 0.0;
        }
        if (to < 0.0)
        {
            limit = min(limit, from /(from - to));
        }
    }
    return limit;
}

public float4 trace_screen_reflections(float4 position)
{
    const float reflection_range = reflection_distance;
    const float origin_offset = min(0.025, 0.5 * camera_clip_distances.x);
    uint width;
    uint height;
    reflection_depth.GetDimensions(width, height);
    const int2 dimensions = int2(width, height);
    const int2 pixel = int2(position.xy);

    float3 surface;
    float3 geometric, direction;
    float smoothness;
    if (!reflection_ray(position, dimensions, surface, geometric, direction, smoothness))
    {
        return float4(0.0);
    }
    const float3 origin = surface + origin_offset * geometric;
    const float4 start = mul(float4(origin, 1.0), view_projection);
    const float4 end = mul(float4(origin + reflection_range * direction, 1.0), view_projection);
    const float limit = limit_reflection_segment(start, end);
    const float ray_extent = limit * reflection_range;
    if (ray_extent < 2.0 * origin_offset)
    {
        return float4(0.0);
    }
    const float4 clipped_end = lerp(start, end, limit);
    const float2 image_extent = float2(dimensions);
    const float2 screen_start = reflection_screen_position(start, image_extent);
    const float2 span = reflection_screen_position(clipped_end, image_extent) - screen_start;
    const float screen_length = max(abs(span.x), abs(span.y));
    if (screen_length < 1.5)
    {
        return float4(0.0);
    }

    const int steps = clamp(int(ceil(screen_length)), 1, reflection_steps);
    const float2 interval = span / float(steps);
    const float pixel_tolerance = 0.85 + 0.5 * screen_length / float(steps);
    [loop]
    for (int i = 0; i < steps; ++i)
    {
        const float2 sample_screen = screen_start +(float(i) + 0.5) * interval;
        const int2 sample_pixel = int2(floor(sample_screen));
        if (all(sample_pixel == pixel))
        {
            continue;
        }
        float3 sample_point;
        float4 sample_geometry;
        if (!reflection_surface(sample_pixel, dimensions, sample_point, sample_geometry))
        {
            continue;
        }
        // The depth surface lies on the triangle plane, which a shading normal
        // (including normal maps and interpolated vertex normals) can tilt.
        const float3 sample_plane = reflection_geometric(sample_pixel);
        const float facing = -dot(direction, sample_plane);
        if (facing <= incidence_threshold)
        {
            continue;
        }

        // Approximate the visible surface locally by the plane from depth and
        // the stored world normal. Resolve the intersection back to a pixel.
        const float hit_distance = dot(origin - sample_point, sample_plane) / facing;
        if (!(hit_distance >= 2.0 * origin_offset && hit_distance < ray_extent))
        {
            continue;
        }
        const float3 hit = origin + hit_distance * direction;
        const float2 hit_screen = reflection_screen_position(mul(float4(hit, 1.0), view_projection),
                image_extent);
        if (any(abs(hit_screen - sample_screen) > pixel_tolerance))
        {
            continue;
        }

        // Without a primitive ID, make both pixels agree on the plane.
        const int2 hit_pixel = int2(floor(hit_screen));
        float3 visible_point;
        float4 visible_geometry;
        if (!reflection_surface(hit_pixel, dimensions, visible_point, visible_geometry))
        {
            continue;
        }
        const float3 visible_plane = reflection_geometric(hit_pixel);
        if (dot(visible_plane, sample_plane) < 0.92)
        {
            continue;
        }
        const float separation = abs(dot(visible_point - hit, visible_plane));
        const float thickness = min(0.018, 0.36 * camera_clip_distances.x) + 0.0015 * length(
                visible_point - camera_position.xyz);
        if (separation >= thickness)
        {
            continue;
        }

        const float2 sides = min(hit_screen, image_extent - hit_screen);
        const float edge_weight = smoothstep(1.0, 16.0, min(sides.x, sides.y));
        const float range_weight = 1.0 - smoothstep(0.72 * reflection_range, reflection_range,
                hit_distance);
        const float surface_weight = smoothstep(incidence_threshold, 0.25,
                facing) *(1.0 - smoothstep(0.45 * thickness, thickness, separation));
        const float confidence = smoothness * edge_weight * range_weight * surface_weight;
        if (confidence > 0.0)
        {
            return float4(pass_input.Load(int3(hit_pixel, 0)).rgb, confidence);
        }
    }
    return float4(0.0);
}
