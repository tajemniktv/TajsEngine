module surface_visibility;

import frame.frame_data;
import transport.ray_query;
import shadows.directional_cascades;
import emitters.lights;
import diagnostics.shadow_receiver;

public float directional_surface_visibility(float3 world, float3 normal, uint trace_shadows,
        uint filter_mode, float filter_scale, float3 smooth_normal = float3(0.0), float2 pixel = float2(0.0))
{
    if (!composable_shadows_enabled() || !directional_shadows_enabled())
    {
        return 1.0;
    }
    const float side = dot(normal, direction_to_light.xyz) < 0.0 ? -1.0 : 1.0;
    const float ray_weight = shadow_ray_weight(world, trace_shadows);
    bool covered = false;
    ShadowEvidence evidence = {};
    evidence.map_value = 1.0;
    if (ray_weight < 1.0)
    {
        // A smooth surface can bend across the shadow kernel. At a shared edge
        // the interpolated normal roughly bisects the neighboring face normals.
        const float bend = saturate(2.0 * length(cross(normal, smooth_normal)));
        evidence.map_value = directional_visibility(world, side * normal, filter_mode, filter_scale,
                bend, covered, evidence.region, evidence.next_weight);
        evidence.flags = 1u | (covered ? 2u : 0u);
    }
    if (trace_shadows == 0u || (covered && ray_weight == 0.0))
    {
        record_shadow_evidence(pixel, 0u, evidence);
        return evidence.map_value;
    }
    const float bias = world_ray_bias(world);
    evidence.origin = shadow_ray_origin(world, normal, direction_to_light.xyz, bias);
    evidence.direction = direction_to_light.xyz;
    evidence.maximum = unbounded_light_distance;
    evidence.ray_weight = covered ? ray_weight : 1.0;
    const bool occluded = ray_shadow_witness(evidence.origin, evidence.direction, evidence.maximum, evidence.caster);
    evidence.flags |= 4u | (occluded ? 8u : 0u);
    record_shadow_evidence(pixel, 0u, evidence);
    return lerp(evidence.map_value, occluded ? 0.0 : 1.0, evidence.ray_weight);
}
