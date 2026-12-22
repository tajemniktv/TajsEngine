import frame.frame_data;
import transport.ray_query;

Texture2D<float4> geometric_normals : register(t123);

static const uint ray_sample_count = 12;

// Midpoint-stratified radii and base-two radical-inverse angles, mapped to a cosine hemisphere.
static const float3 hemisphere_samples[ray_sample_count] =
{
    float3(0.20412415, 0.00000000, 0.97894501), float3(-0.35355339, 0.00000000, 0.93541435),
    float3(0.00000000, 0.45643546, 0.88975652), float3(0.00000000, -0.54006172, 0.84162541),
    float3(0.43301270, 0.43301270, 0.79056942), float3(-0.47871355, -0.47871355, 0.73598007),
    float3(-0.52041650, 0.52041650, 0.67700320), float3(0.55901699, -0.55901699, 0.61237244),
    float3(0.77756049, 0.32207610, 0.54006172), float3(-0.82202784, -0.34049508, 0.45643546),
    float3(-0.35796757, 0.86421017, 0.35355339), float3(0.37462604, -0.90442726, 0.20412415),
};

float pixel_rotation(uint2 pixel)
{
    uint bits = pixel.x * 0x9e3779b9u ^ pixel.y * 0x85ebca6bu;
    bits ^= bits >> 16;
    bits *= 0x7feb352du;
    return float((bits ^(bits >> 15)) & 0xffffu) *(6.28318530718 / 65536.0);
}

float RayAmbientOcclusion(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    const int3 pixel = int3(int2(position.xy), 0);
    const float depth = pass_input.Load(pixel).r;
    const float radius = ambient_controls.x;
    const float strength = ambient_controls.y;
    if (!(depth >= 0.0 && depth < 1.0 && radius > 0.0 && strength > 0.0) ||
            !isfinite(radius) || !isfinite(strength))
    {
        return 1.0;
    }

    const float4 geometry = geometric_normals.Load(pixel);
    const float3 normal_sample = geometry.xyz;
    const float normal_length_squared = dot(normal_sample, normal_sample);
    if (!(normal_length_squared > 1e-5) || !isfinite(normal_length_squared))
    {
        return 1.0;
    }
    const float3 normal = normal_sample * rsqrt(normal_length_squared);
    const float3 world = surface_position(position.xy, depth, geometry);
    const float bias = world_ray_bias(world, min(camera_clip_distances.x * 0.002, 0.0001));
    const float minimum = bias * 0.25;
    const float maximum = radius - bias;
    if (!(maximum > minimum) || !all(isfinite(world)))
    {
        return 1.0;
    }

    const float3 basis_axis = abs(normal.z) < 0.999 ? float3(0, 0, 1) : float3(0, 1, 0);
    const float3 tangent = normalize(cross(basis_axis, normal));
    const float3 bitangent = cross(normal, tangent);
    float sine, cosine;
    sincos(pixel_rotation(uint2(pixel.xy)), sine, cosine);
    const float3 rotated_tangent = tangent * cosine + bitangent * sine;
    const float3 rotated_bitangent = bitangent * cosine - tangent * sine;
    const float3 origin = world + normal * bias;

    const uint mask = uint(ambient_controls.z);
    uint blocked = 0;
    [loop] for (uint remaining = mask; remaining != 0; remaining &= remaining - 1)
    {
        const uint i = firstbitlow(remaining);
        const float3 sample = hemisphere_samples[i];
        const float3 direction =
        sample.x * rotated_tangent + sample.y * rotated_bitangent + sample.z * normal;
        blocked += ray_occluded(origin, direction, minimum, maximum) ? 1u : 0u;
    }
    // Keep the original constant divisor for full sampling. A runtime
    // reciprocal can round visibility to a different R8 value at ties.
    if (mask == (1u << ray_sample_count) - 1u)
    {
        return saturate(1.0 - strength *(float(blocked) / float(ray_sample_count)));
    }
    return saturate(1.0 - strength *(float(blocked) / float(countbits(mask))));
}

#ifdef TAJS_RAY_DIAGNOSTICS
float RayAmbientOcclusionCounters(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    return RayAmbientOcclusion(position, uv);
}
#endif
