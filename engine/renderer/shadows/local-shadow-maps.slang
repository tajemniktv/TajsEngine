module local_shadow_maps;

import emitters.lights;

struct LocalShadowMatrix
{
    row_major float4x4 view_projection;
};

Texture2DArray<float> local_shadow_depth : register(t121);
StructuredBuffer<LocalShadowMatrix> local_shadow_matrices : register(t122);

uint local_shadow_point_face(float3 separation)
{
    const float3 magnitude = abs(separation);
    if (magnitude.x >= magnitude.y && magnitude.x >= magnitude.z)
    {
        return separation.x >= 0 ? 0u : 1u;
    }
    if (magnitude.y >= magnitude.z)
    {
        return separation.y >= 0 ? 2u : 3u;
    }
    return separation.z >= 0 ? 4u : 5u;
}

public float raster_local_visibility(AnalyticLight light, float3 world, float3 normal,
        uint filtered)
{
    if (light.shadow_slice == 0xffffffffu ||(light.kind != 1u && light.kind != 2u))
    {
        return 1.0;
    }
    const float3 separation = world - light.position;
    const float distance = length(separation);
    if (distance <= 1e-6 || distance >= light.range)
    {
        return 1.0;
    }
    const uint slice = light.shadow_slice +(light.kind == 1u ? local_shadow_point_face(
                    separation) : 0u);
    uint width, height, layers;
    local_shadow_depth.GetDimensions(width, height, layers);
    if (slice >= layers || width == 0u || height == 0u)
    {
        return 1.0;
    }

    const float4x4 view_projection = local_shadow_matrices[slice].view_projection;
    const float4 clip = mul(float4(world, 1.0), view_projection);
    if (clip.w <= 0.0 || clip.z < 0.0 || clip.z > clip.w || any(abs(clip.xy) > clip.w))
    {
        return 1.0;
    }
    const float3 clip_x = float3(view_projection[0] [0], view_projection[1] [0],
            view_projection[2] [0]);
    const float world_texel =(2.0 * clip.w) /(length(clip_x) * float(width));
    const float3 toward_light = -separation / distance;
    const float facing = saturate(dot(normal, toward_light));
    // Offset the receiver in world units so the bias grows with the perspective texel footprint.
    const float3 receiver =
    world + world_texel *(0.2 * toward_light +(0.2 + 0.55 *(1.0 - facing)) * normal);
    const float4 biased_clip = mul(float4(receiver, 1.0), view_projection);
    if (biased_clip.w <= 0.0 || biased_clip.z < 0.0 || biased_clip.z > biased_clip.w || any(abs(
                            biased_clip.xy) > biased_clip.w))
    {
        return 1.0;
    }
    const float3 ndc = biased_clip.xyz / biased_clip.w;
    const float2 uv = ndc.xy * float2(0.5, -0.5) + 0.5;
    const int2 size = int2(width, height);
    const int2 center = clamp(int2(uv * size), int2(0), size - 1);
    const float receiver_depth = ndc.z - 2e-7;
    if (filtered == 0u)
    {
        return receiver_depth <= local_shadow_depth.Load(int4(center, int(slice), 0)) ? 1.0 : 0.0;
    }
    float visible = 0.0;
    [unroll] for (int y = -1; y <= 1; ++y)
    {
        [unroll] for (int x = -1; x <= 1; ++x)
        {
            const int2 tap = clamp(center + int2(x, y), int2(0), size - 1);
            visible += receiver_depth <= local_shadow_depth.Load(int4(tap, int(slice),
                            0)) ? 1.0 : 0.0;
        }
    }
    return visible / 9.0;
}
