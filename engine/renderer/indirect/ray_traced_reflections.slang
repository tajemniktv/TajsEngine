import frame.frame_data;
#ifdef TAJS_SECONDARY_TRIAL
import indirect.secondary_hit;
#endif
import frame.atmosphere_view;
import indirect.screen_reflection_trace;
import indirect.secondary_radiance;
import transport.ray_query;
import diagnostics.ray_counters;
import transport.ray_surface;

bool select_reflection(int2 pixel, uint width, uint height, bool eligible)
{
    if (indirect_work.x >= indirect_work.z)
        return eligible;

    const uint col = (uint(pixel.x) + 17u * uint(pixel.y)) % width;
    const uint row = (uint(pixel.y) + 37u * col) % height;
    const uint rank = row * width + col;
    const bool uniform_slot = (rank + indirect_work.z - indirect_work.y) % indirect_work.z < indirect_work.x;
    return eligible && uniform_slot;
}

float4 RayTracedReflections(float4 position : SV_Position) : SV_Target0
{
    if (path_options.z == 0u)
    {
        return float4(0.0);
    }
    uint width, height;
    reflection_depth.GetDimensions(width, height);
    const int2 pixel = int2(position.xy);
    float3 receiver, geometric, direction;
    float smoothness;
    const bool eligible = reflection_ray(position, int2(width, height), receiver, geometric, direction, smoothness);
    const bool issued = select_reflection(pixel, width, height, eligible);
    if (!eligible)
        return float4(0.0);

    ray_counter_add(18u);
    if (!issued)
    {
        // Stable unjittered inputs retain skipped pixels, including true misses.
        if ((indirect_work.w & 1u) != 0u)
            discard;
        return float4(0.0);
    }
    ray_counter_add(19u);
#ifdef TAJS_SECONDARY_TRIAL
    secondary_query(true);
#endif
    const float hemisphere = dot(direction, geometric);
    const float bias = world_ray_bias(receiver);
    const float3 origin = receiver +(geometric + direction) * bias;
    RayHit hit;
    if (!ray_nearest(origin, direction, bias, reflection_distance, hit))
    {
#ifdef TAJS_SECONDARY_TRIAL
        secondary_miss(true);
#endif
        // The base lighting already resolves the environment on a miss.
        return float4(0.0);
    }

    const float range_fade = 1.0 - smoothstep(0.72 * reflection_distance, reflection_distance,
            hit.distance);
    const float world_weight = smoothness * range_fade *
                               smoothstep(0.0, 0.08, hemisphere);
    if (world_weight <= 0.0)
    {
        return float4(0.0);
    }
    const float3 world = secondary_hit_radiance(hit, -direction, world_ray_bias(hit.position), secondary_reflection);
    if (!all(isfinite(world)))
    {
        return float4(0.0);
    }

    const float3 transmission = surface_atmosphere_transmittance(position.xy, reflection_depth.Load(int3(pixel, 0)));
    // Composition applies the confidence once and retains the environment on misses.
    return float4(transmission * max(world, 0.0), saturate(world_weight));
}

#ifndef TAJS_RAY_DIAGNOSTICS
#define TAJS_RAY_DIAGNOSTICS 0
#endif
#if TAJS_RAY_DIAGNOSTICS
float4 RayTracedReflectionsCounters(float4 position : SV_Position) : SV_Target0
{
    return RayTracedReflections(position);
}
#endif
