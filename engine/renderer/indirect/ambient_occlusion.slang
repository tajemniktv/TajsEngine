import frame.frame_data;

Texture2D<float4> camera_normal_roughness : register(t1);

cbuffer OcclusionProjection : register(b1)
{
    float4 projection_coefficients; // Camera::projection _11, _22, _33, _43.
    float radius;
    float intensity;
};

static const uint pair_count = 12;
static const float horizon = 0.085;

// ASSAO disk offsets and tap weights. Every offset is also sampled mirrored.
static const float3 sample_pairs[pair_count] =
{
    float3(0.78488064, 0.56661671, 1.50), float3(0.26022232, -0.29575172, 1.50),
    float3(0.10459357, 0.08372527, 1.11), float3(-0.68286800, 0.04963045, 1.09),
    float3(-0.13570161, -0.64190155, 1.25), float3(-0.26193795, -0.08205118, 0.67),
    float3(-0.61177456, 0.66664219, 0.71), float3(0.43675563, 0.25119025, 0.61),
    float3(0.07884444, 0.86618668, 0.64), float3(-0.12790935, -0.29869005, 0.60),
    float3(-0.04031125, 0.02413622, 0.60), float3(0.16201244, -0.52851415, 0.79),
};

float3 view_position(int2 pixel, float depth, float2 dimensions)
{
    const float view_z = projection_coefficients.w /(depth - projection_coefficients.z);
    const float2 uv =(float2(pixel) + 0.5) / dimensions;
    const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    return float3(ndc *(view_z / projection_coefficients.xy), view_z);
}

bool read_view_position(int2 pixel, int2 dimensions, out float3 position)
{
    position = 0.0;
    if (any(pixel < 0) || any(pixel >= dimensions))
    {
        return false;
    }
    const float depth = pass_input.Load(int3(pixel, 0)).r;
    if (depth >= 1.0)
    {
        return false;
    }
    position = view_position(pixel, depth, float2(dimensions));
    return true;
}

float3 view_normal(float3 world_normal)
{
    // For this perspective projection, clip x/y and w are scaled view axes.
    const float3 right = float3(view_projection[0] [0], view_projection[1] [0],
            view_projection[2] [0]) /
    projection_coefficients.x;
    const float3 up = float3(view_projection[0] [1], view_projection[1] [1],
            view_projection[2] [1]) /
    projection_coefficients.y;
    const float3 forward = float3(view_projection[0] [3], view_projection[1] [3],
            view_projection[2] [3]);
    return float3(dot(world_normal, right), dot(world_normal, up), dot(world_normal, forward));
}

float obscurance(float3 hit_delta, float3 normal)
{
    const float distance_squared = dot(hit_delta, hit_delta);
    if (distance_squared <= 1.0e-8 || distance_squared >= radius * radius)
    {
        return 0.0;
    }
    const float hemisphere = dot(normal, hit_delta) * rsqrt(distance_squared);
    const float falloff = 1.0 - distance_squared /(radius * radius);
    return max(hemisphere - horizon, 0.0) * falloff;
}

float AmbientOcclusion(float4 position : SV_Position) : SV_Target
{
    uint width;
    uint height;
    pass_input.GetDimensions(width, height);
    const int2 dimensions = int2(width, height);
    const int2 pixel = int2(position.xy);
    float3 center;
    if (!read_view_position(pixel, dimensions, center))
    {
        return 1.0;
    }

    const float3 normal_sample = view_normal(camera_normal_roughness.Load(int3(pixel, 0)).xyz);
    const float normal_length_squared = dot(normal_sample, normal_sample);
    if (normal_length_squared <= 1.0e-5)
    {
        return 1.0;
    }
    const float3 normal = normal_sample * rsqrt(normal_length_squared);
    const float2 disk_in_pixels = projection_coefficients.xy * float2(
            dimensions) *(0.425 * radius / center.z);
    float total = 0.0;
    float total_weight = 0.0;
    [unroll]
    for (uint i = 0; i < pair_count; ++i)
    {
        const float3 tap = sample_pairs[i];
        const int2 offset = int2(round(tap.xy * disk_in_pixels));
        float3 sample_position;
        if (read_view_position(pixel + offset, dimensions, sample_position))
        {
            total += tap.z * obscurance(sample_position - center, normal);
        }
        if (read_view_position(pixel - offset, dimensions, sample_position))
        {
            total += tap.z * obscurance(sample_position - center, normal);
        }
        // Offscreen and sky taps contribute zero obscurance at constant weight.
        total_weight += 2.0 * tap.z;
    }
    return saturate(1.0 - intensity *(total / total_weight));
}
