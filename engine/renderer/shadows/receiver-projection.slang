module receiver_projection;

import frame.frame_data;
import transport.ray_query;
import emitters.lights;

// The camera ray and source are common to all lights on this receiver.
// Cache the geometric result, including a failed or ambiguous search.
// Light support and occlusion must be evaluated per connection.
public struct ReceiverProjection
{
    public uint source;
    public uint flags;
    public bool valid;
    public float3 anchor;
    public float3 geometric;
};

// Search one pixel's world-space width on either side of the camera
// receiver. A second hit, a back-facing source or a source farther
// from the camera cannot justify lifting a buried receiver.
public void locate_receiver(float3 world, float3 normal, inout ReceiverProjection projection)
{
#if defined(TAJS_PROJECT_SHADOW_RECEIVER) || defined(TAJS_SHADOW_RECEIVER)
    if (projection.source == 0xffffffffu || (path_options.z & 1u) == 0u)
        return;
    const float3 view = surface_view_direction(world);
    const float3 y = float3(view_projection[0][1], view_projection[1][1], view_projection[2][1]);
    const float radius = 2.0 * surface_controls.y * mul(float4(world, 1.0), view_projection).w / length(y);
    if (!isfinite(radius) || radius <= world_ray_bias(world))
        return;
    float distance;
    bool ambiguous;
    projection.flags = 32u;
    if (!ray_project_source(projection.source, world + view * radius, -view, radius * 2.0,
            distance, projection.geometric, ambiguous))
    {
        projection.flags |= ambiguous ? 128u : 0u;
        return;
    }
    const float lift = radius - distance;
    if (!(lift > world_ray_bias(world) && lift < radius && dot(projection.geometric, normal) > 0.0))
        return;
    projection.anchor = world + view * lift;
    const float4 clip = mul(float4(projection.anchor, 1.0), view_projection);
    projection.valid = clip.z >= 0.0 && clip.z <= clip.w;
#endif
}

public bool project_local_receiver(float3 normal, AnalyticLight light, float3 direction,
        ReceiverProjection projection, inout uint flags, out float3 toward, out float distance)
{
    toward = 0.0;
    distance = 0.0;
#if defined(TAJS_PROJECT_SHADOW_RECEIVER) || defined(TAJS_SHADOW_RECEIVER)
    if ((light.kind != 1u && light.kind != 2u) || dot(normal, direction) <= 0.0)
        return false;
    flags |= projection.flags;
    if (!projection.valid)
        return false;
    // Keep the original incident radiance and BSDF. Only the visibility
    // connection moves, and only within the same cone, range and side.
    float3 incident;
    if (!analytic_light_incident(light, projection.anchor, toward, incident, distance))
        return false;
    return dot(normal, toward) > 0.0 && dot(projection.geometric, toward) > 0.0 &&
            isfinite(distance) && distance > 2.0 * world_ray_bias(projection.anchor);
#else
    return false;
#endif
}
