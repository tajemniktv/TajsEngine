module local_shadow_rays;

import frame.frame_data;
import emitters.direct_sampling;
import diagnostics.shadow_receiver;
import shadows.receiver_projection;
import transport.ray_query;

Texture2D<uint4> receiver_lights : register(t152);

public uint4 receiver_tile(float2 pixel)
{
    uint4 tile = uint4(255u, 0u, 0u, 0u);
    if ((composable_controls & 32u) != 0u)
    {
        tile = receiver_lights.Load(int3(uint2(pixel) / 8u, 0));
    }
    return tile;
}

// The dedicated directional row never occupies a bit. Use the scene row,
// independent of spatial iteration order or receiver list overflow.
public uint2 local_shadow_bit(uint row)
{
    const uint bit = 1u << ((row - 1u) & 31u);
    return row <= 32u ? uint2(bit, 0u) : uint2(0u, bit);
}

public bool trace_local_blocker(float3 world, float3 geometric_normal, AnalyticLightSample candidate,
        float bias, inout ShadowEvidence evidence, ReceiverProjection projection)
{
    float3 receiver = world;
    float3 direction = candidate.direction;
    float distance = candidate.distance;
    bool occluded = false;
    [loop] for (uint attempt = 0u; attempt < 2u; ++attempt)
    {
        evidence.origin = shadow_ray_origin(receiver, geometric_normal, direction, bias);
        evidence.bias = evidence.origin - receiver;
        evidence.direction = direction;
        evidence.maximum = shadow_ray_maximum(distance, bias);
        occluded = ray_shadow_witness(evidence.origin, direction, evidence.maximum, evidence.caster);
        if (attempt != 0u || !occluded || evidence.caster != projection.source)
            break;
        if (!project_local_receiver(geometric_normal, candidate.light, candidate.direction,
                projection, evidence.flags, direction, distance))
            break;
        receiver = projection.anchor;
        bias = world_ray_bias(receiver);
        evidence.flags |= 64u;
    }
    evidence.flags |= 4u | (occluded ? 8u : 0u);
    return occluded;
}
