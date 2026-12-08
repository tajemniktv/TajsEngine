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

float3 sample_world_position(int2 pixel, float depth, float2 dimensions)
{
    const float2 uv =(float2(pixel) + 0.5) / dimensions;
    const float2 ndc = uv * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 world = mul(float4(ndc, depth, 1.0), surface_inverse_view_projection);
    return world.xyz / world.w;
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
    position = sample_world_position(pixel, depth, float2(dimensions));
    return true;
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

    const float3 normal_sample = camera_normal_roughness.Load(int3(pixel, 0)).xyz;
    const float normal_length_squared = dot(normal_sample, normal_sample);
    if (normal_length_squared <= 1.0e-5)
    {
        return 1.0;
    }
    const float3 normal = normal_sample * rsqrt(normal_length_squared);
    const float projection_scale = camera_clip_distances.z != 0.0 ? 1.0 :
        camera_linear_depth(pass_input.Load(int3(pixel, 0)).r);
    const float2 disk_in_pixels = projection_coefficients.xy * float2(
            dimensions) *(0.425 * radius / projection_scale);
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
