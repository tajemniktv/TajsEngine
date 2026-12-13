import frame.frame_data;
#ifdef TAJS_SECONDARY_TRIAL
import indirect.secondary_hit;
#endif
import frame.atmosphere_view;
import indirect.screen_reflection_trace;
import transport.ray_query;
import diagnostics.ray_counters;
import transport.ray_surface;
import emitters.environment;
import materials.pbr;
import materials.environment_lighting;

Texture2D<float4> reflection_source : register(t125);

float3 reflected_surface_radiance(RayHit hit, float3 view)
{
    const RaySurfaceMaterial material = ray_surface_material(hit, view);
    if (material.pbr.unlit)
    {
        return material.emission;
    }
#ifdef TAJS_SECONDARY_TRIAL
    const float3 direct = secondary_direct(hit, material, view, ray_surface_bias(hit.position), composable_shadows_enabled(), true);
#else
    const float3 direct = ray_surface_direct(hit, material, view, ray_surface_bias(hit.position), 0u, composable_shadows_enabled());
#endif
    return material.emission + direct + material_environment(material.pbr, view, composable_diffuse_indirect_enabled());
}

float4 trace_ray_reflection(float4 position, float4 screen)
{
    if (path_options.z == 0u)
    {
        return screen;
    }
    uint width, height;
    pass_input.GetDimensions(width, height);
    const int2 pixel = int2(position.xy);
    float3 receiver, geometric, direction;
    float smoothness;
    if (!reflection_ray(position, int2(width, height), receiver, geometric, direction, smoothness))
    {
        return screen;
    }
    const float screen_quality = saturate(screen.a / smoothness);
    const float world_gate = 1.0 - smoothstep(0.50, 0.85, screen_quality);
    if (world_gate <= 0.0)
    {
        return screen;
    }

    ray_counter_add(18u);
    if (indirect_work.x < indirect_work.z)
    {
        // Two reversible shears spread a contiguous interval across the view.
        // Each candidate has exactly one slot, even at prime or odd extents.
        const uint col = (uint(pixel.x) + 17u * uint(pixel.y)) % width;
        const uint row = (uint(pixel.y) + 37u * col) % height;
        const uint rank = row * width + col;
        if ((rank + indirect_work.z - indirect_work.y) % indirect_work.z >= indirect_work.x)
        {
            // With identical unjittered inputs the previous target is already
            // correct for skipped pixels, including fallback on a true miss.
            if (indirect_work.w != 0u)
            {
                discard;
            }
            return screen;
        }
    }
    ray_counter_add(19u);
#ifdef TAJS_SECONDARY_TRIAL
    secondary_query(true);
#endif
    const float hemisphere = dot(direction, geometric);
    const float bias = ray_surface_bias(receiver);
    const float3 origin = receiver +(geometric + direction) * bias;
    RayHit hit;
    if (!ray_nearest(origin, direction, bias, reflection_distance, hit))
    {
#ifdef TAJS_SECONDARY_TRIAL
        secondary_miss(true);
#endif
        // The base lighting already resolves the environment when neither geometry source hits.
        return screen;
    }

    const float range_fade = 1.0 - smoothstep(0.72 * reflection_distance, reflection_distance,
            hit.distance);
    const float world_weight = max(smoothness - screen.a, 0.0) * world_gate * range_fade *
                               smoothstep(0.0, 0.08, hemisphere);
    if (world_weight <= 0.0)
    {
        return screen;
    }
    const float3 world = reflected_surface_radiance(hit, -direction);
    if (!all(isfinite(world)))
    {
        return screen;
    }

    // The screen sample already contains camera haze. Apply receiver-to-camera
    // extinction only to the independently shaded world contribution.
    const float3 transmission = surface_atmosphere_transmittance(position.xy, pass_input.Load(int3(pixel, 0)).r);
    // Return a weighted straight color. Composition multiplies it by confidence.
    const float confidence = screen.a + world_weight;
    const float3 radiance =(screen.rgb * screen.a + transmission * max(world, 0.0) * world_weight) / confidence;
    return float4(radiance, saturate(confidence));
}

float4 HybridReflections(float4 position : SV_Position) : SV_Target0
{
    const float4 sample = trace_screen_reflections(position, reflection_source);
    const float4 screen = all(isfinite(sample)) ? sample : float4(0.0);
    const float4 result = trace_ray_reflection(position, screen);
    // Keep source attribution through the merge only for the weights view.
    // A black hit and a miss have different ownership despite identical RGB.
    if ((composable_controls & 16u) != 0u)
    {
        return float4(screen.a, max(0.0, result.a - screen.a), 0.0, result.a);
    }
    return result;
}

float4 RayTracedReflections(float4 position : SV_Position) : SV_Target0
{
    return trace_ray_reflection(position, float4(0.0));
}

#ifndef TAJS_RAY_DIAGNOSTICS
#define TAJS_RAY_DIAGNOSTICS 0
#endif
#if TAJS_RAY_DIAGNOSTICS
float4 HybridReflectionsCounters(float4 position : SV_Position) : SV_Target0
{
    return HybridReflections(position);
}

float4 RayTracedReflectionsCounters(float4 position : SV_Position) : SV_Target0
{
    return RayTracedReflections(position);
}
#endif
