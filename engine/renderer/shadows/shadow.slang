import frame.frame_data;
import frame.raster_surface;
import materials.surface_eval;

cbuffer ShadowFilter : register(b1)
{
    float filter_scale;
};

Surface ShadowVertex(Vertex input)
{
    Surface surface = instance_surface(input);
    surface.position = mul(float4(surface.world, 1.0), light_view_projection);
    return surface;
}

void ShadowCoverage(Surface input, bool front_face : SV_IsFrontFace)
{
    require_coverage(input, front_face);
}

float3 shadow_location(Surface input, float3 normal)
{
    float3 receiver = input.world + normal * min(0.015, 0.3 * camera_clip_distances.x);
    float4 clip = mul(float4(receiver, 1.0), light_view_projection);
    float3 projected = clip.xyz / clip.w;
    return float3(projected.xy * float2(0.5, -0.5) + 0.5, projected.z - 0.00008);
}

float2 receiver_depth_gradient(float3 location)
{
    const float3 dx = ddx(location);
    const float3 dy = ddy(location);
    const float determinant = dx.x * dy.y - dx.y * dy.x;
    if (abs(determinant) < 1e-10)
    {
        return 0.0;
    }
    return clamp(float2(dy.y * dx.z - dx.y * dy.z, dx.x * dy.z - dy.x * dx.z) / determinant, -8.0,
            8.0);
}

float shadow_compare(float3 location, float2 depth_gradient, int2 offset, int2 size)
{
    const int2 texel = clamp(int2(location.xy * size) + offset, 0, size - 1);
    const float2 center =(float2(texel) + 0.5) / size;
    // Compare at the sampled texel center on the receiver's surface plane.
    const float receiver_depth = location.z + dot(center - location.xy, depth_gradient);
    return receiver_depth <= pass_input.Load(int3(texel, 0)).r ? 1.0 : 0.0;
}

bool outside_map(float3 location)
{
    return any(location < 0.0) || any(location > 1.0);
}

float HardVisibility(Surface input, bool front_face : SV_IsFrontFace) : SV_Target
{
    require_coverage(input, front_face);
    const float3 normal = material_geometric_normal(input, front_face);
    const float3 location = shadow_location(input, normal);
    const float2 depth_gradient = receiver_depth_gradient(location);
    uint width, height;
    pass_input.GetDimensions(width, height);
    if (dot(normal, direction_to_light.xyz) <= 0.0)
    {
        return 0.0;
    }
    return outside_map(location) ? 1.0 : shadow_compare(location, depth_gradient, int2(0, 0), int2(
                    width, height));
}

float FilteredVisibility(Surface input, bool front_face : SV_IsFrontFace) : SV_Target
{
    require_coverage(input, front_face);
    const float3 normal = material_geometric_normal(input, front_face);
    const float3 location = shadow_location(input, normal);
    const float2 depth_gradient = receiver_depth_gradient(location);
    if (dot(normal, direction_to_light.xyz) <= 0.0)
    {
        return 0.0;
    }
    if (outside_map(location))
    {
        return 1.0;
    }
    uint width, height;
    pass_input.GetDimensions(width, height);
    const int2 size = int2(width, height);
    float visibility = 0.0;
    [unroll] for (int y = -2; y <= 2; ++y)
    {
        [unroll] for (int x = -2; x <= 2; ++x)
        {
            visibility += shadow_compare(location, depth_gradient, int2(round(float2(x,
                                            y) * filter_scale)), size);
        }
    }
    return visibility / 25.0;
}
