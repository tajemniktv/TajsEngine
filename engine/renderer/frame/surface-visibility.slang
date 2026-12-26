module surface_visibility;

import frame.frame_data;
import transport.ray_query;
import shadows.directional_cascades;
import emitters.lights;
import diagnostics.shadow_receiver;

// Search one pixel's world-space width on either side of the camera
// receiver. A second hit, a back-facing source or a source farther
// from the camera cannot justify lifting a buried receiver.
bool project_shadow_receiver(uint source, float3 world, float3 normal, out float3 anchor, inout uint flags)
{
    anchor = world;
#if !defined(TAJS_PROJECT_SHADOW_RECEIVER) && !defined(TAJS_SHADOW_RECEIVER)
    return false;
#else
    if (source == 0xffffffffu || (path_options.z & 1u) == 0u ||
            dot(normal, direction_to_light.xyz) <= 0.0)
        return false;
    const float3 view = surface_view_direction(world);
    const float3 y = float3(view_projection[0][1], view_projection[1][1], view_projection[2][1]);
    const float radius = 2.0 * surface_controls.y * mul(float4(world, 1.0), view_projection).w / length(y);
    if (!isfinite(radius) || radius <= world_ray_bias(world))
        return false;
    float distance;
    float3 geometric;
    bool ambiguous;
    flags |= 32u;
    if (!ray_project_source(source, world + view * radius, -view, radius * 2.0, distance, geometric, ambiguous))
    {
        flags |= ambiguous ? 128u : 0u;
        return false;
    }
    const float lift = radius - distance;
    if (!(lift > world_ray_bias(world) && lift < radius && dot(geometric, normal) > 0.0 &&
            dot(geometric, direction_to_light.xyz) > 0.0))
        return false;
    const float3 projected = world + view * lift;
    const float4 clip = mul(float4(projected, 1.0), view_projection);
    if (!(clip.z >= 0.0 && clip.z <= clip.w))
        return false;
    anchor = projected;
    return true;
#endif
}

public float directional_surface_visibility(float3 world, float3 normal, uint trace_shadows,
        uint filter_mode, float filter_scale, float3 smooth_normal = float3(0.0), float2 pixel = float2(0.0),
        uint projection_source = 0xffffffffu, float3 projection_origin = float3(0.0))
{
    if (!composable_shadows_enabled() || !directional_shadows_enabled())
    {
        return 1.0;
    }
    const float side = dot(normal, direction_to_light.xyz) < 0.0 ? -1.0 : 1.0;
    ShadowEvidence evidence = {};
    evidence.map_value = 1.0;
    evidence.geometric = normal;
    evidence.smooth_normal = smooth_normal;
    float3 receiver = world;
    if (trace_shadows == 0u)
    {
        // A smooth surface can bend across the shadow kernel. At a shared edge
        // the interpolated normal roughly bisects the neighboring face normals.
        const float bend = saturate(2.0 * length(cross(normal, smooth_normal)));
        [loop] for (uint attempt = 0u; attempt < 2u; ++attempt)
        {
            bool covered;
            ShadowEvidence next = evidence;
            next.map_value = directional_visibility(receiver, side * normal, filter_mode, filter_scale,
                    bend, covered, next.region, next.next_weight, next.comparison, next.bias);
            // A missing projected sample cannot replace a covered map.
            if (attempt != 0u && !covered)
                break;
            next.flags |= 1u | (covered ? 2u : 0u) | (attempt != 0u ? 64u : 0u);
            next.origin = receiver;
            evidence = next;
            if (attempt != 0u || !covered || evidence.map_value >= 1.0)
                break;
            if (!project_shadow_receiver(projection_source, world, normal, receiver, evidence.flags))
                break;
        }
        record_shadow_evidence(pixel, 0u, evidence);
        return evidence.map_value;
    }
    const float bias = world_ray_bias(world);
    evidence.direction = direction_to_light.xyz;
    evidence.maximum = unbounded_light_distance;
    evidence.ray_weight = 1.0;
    bool occluded = false;
    [loop] for (uint attempt = 0u; attempt < 2u; ++attempt)
    {
        evidence.origin = shadow_ray_origin(receiver, normal, evidence.direction, bias);
        evidence.bias = evidence.origin - receiver;
        occluded = ray_shadow_witness(evidence.origin, evidence.direction, evidence.maximum, evidence.caster);
        // Keep every real caster, including another triangle on this same
        // placement. A corrected origin needs a new full visibility query.
        if (attempt != 0u || !occluded || evidence.caster != projection_source)
            break;
        if (!project_shadow_receiver(projection_source, projection_origin, normal, receiver, evidence.flags))
            break;
        evidence.flags |= 64u;
    }
    evidence.flags |= 4u | (occluded ? 8u : 0u);
    record_shadow_evidence(pixel, 0u, evidence);
    return occluded ? 0.0 : 1.0;
}
