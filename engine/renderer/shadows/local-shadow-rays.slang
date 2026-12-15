module local_shadow_rays;

import frame.frame_data;
import emitters.direct_sampling;
import diagnostics.shadow_receiver;
import transport.ray_query;

#if defined(TAJS_EXTENDED_MATERIAL_BINDINGS) || defined(TAJS_DIRECT_MATERIAL_BINDINGS)
Texture2D<uint4> receiver_lights : register(t152);
#endif

public uint4 receiver_tile(float2 pixel)
{
    uint4 tile = uint4(255u, 0u, 0u, 0u);
#if defined(TAJS_EXTENDED_MATERIAL_BINDINGS) || defined(TAJS_DIRECT_MATERIAL_BINDINGS)
    if ((composable_controls & 32u) != 0u)
    {
        tile = receiver_lights.Load(int3(uint2(pixel) / 8u, 0));
    }
#endif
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
        float bias, inout ShadowEvidence evidence)
{
    const float3 direction = candidate.direction;
    evidence.origin = shadow_ray_origin(world, geometric_normal, direction, bias);
    evidence.direction = direction;
    evidence.maximum = shadow_ray_maximum(candidate.distance, bias);
    const bool occluded = ray_shadow_witness(evidence.origin, direction, evidence.maximum, evidence.caster);
    evidence.flags |= 4u | (occluded ? 8u : 0u);
    return occluded;
}
