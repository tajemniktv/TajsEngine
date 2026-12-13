import frame.frame_data;
import reconstruction.temporal_guides;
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

Texture2D<uint4> reflection_history_surface : register(t1);
Texture2D<uint2> reflection_entity : register(t124);
Texture2D<float4> reflection_motion : register(t127);
Texture2D<float4> reflection_source : register(t125);

// Estimate recent confidence from the fraction of the previous bilinear
// footprint still on this surface. Projection validity alone misses occlusion.
float reflection_history_coverage(int2 pixel, int2 size, out float movement)
{
    movement = 0.0;
    if (temporal_controls.x <= 0.0)
        return 0.0;

    const float4 motion = reflection_motion.Load(int3(pixel, 0));
    const uint2 entity = reflection_entity.Load(int3(pixel, 0));
    const float2 uv = (float2(pixel) + 0.5) / float2(size) + motion.xy;
    if (!guide_valid_motion(motion) || !any(entity != 0u) || any(uv < 0.0) || any(uv >= 1.0))
        return 0.0;

    movement = length(motion.xy * float2(size));
    const float tolerance = device_depth_tolerance(previous_view_projection, motion.z);
    const float2 previous = uv * float2(size) - 0.5;
    const int2 base = int2(floor(previous));
    const float2 fraction = frac(previous);
    float coverage = 0.0;
    [unroll] for (int y = 0; y < 2; ++y)
    {
        [unroll] for (int x = 0; x < 2; ++x)
        {
            const int2 tap = base + int2(x, y);
            if (any(tap < 0) || any(tap >= size))
                continue;
            const uint4 surface = reflection_history_surface.Load(int3(tap, 0));
            if (guide_accept_surface(surface, entity, motion.z, tolerance))
                coverage += (x != 0 ? fraction.x : 1.0 - fraction.x) * (y != 0 ? fraction.y : 1.0 - fraction.y);
        }
    }
    return saturate(coverage);
}

bool select_reflection(int2 pixel, uint width, uint height, bool eligible)
{
    if (indirect_work.x >= indirect_work.z && (indirect_work.w & 4u) == 0u)
        return eligible;

    // Keep uniform ownership identical in both arms. A wrapped interval
    // starts a new sweep (opposite protected parity) below the first rank.
    const uint col = (uint(pixel.x) + 17u * uint(pixel.y)) % width;
    const uint row = (uint(pixel.y) + 37u * col) % height;
    const uint rank = row * width + col;
    const bool uniform_slot = (rank + indirect_work.z - indirect_work.y) % indirect_work.z < indirect_work.x;
    const bool adaptive = (indirect_work.w & 2u) != 0u;
    const bool capture = (indirect_work.w & 4u) != 0u;
    if (!adaptive && !capture)
        return eligible && uniform_slot;

    const uint parity = (indirect_work.w >> 3u) ^ (rank < indirect_work.y ? 1u : 0u);
    const bool guaranteed = uniform_slot && (rank & 1u) == parity;
    uint mask = 0u;
    if (eligible)
    {
        float motion;
        const float coverage = reflection_history_coverage(pixel, int2(width, height), motion);
        const float gloss = 1.0 - saturate(reflection_normal_roughness.Load(int3(pixel, 0)).w);
        const float confidence = coverage * (1.0 - 0.75 * smoothstep(1.0, 16.0, motion));
        const float priority = 0.625 * (1.0 - confidence) + 0.375 * gloss;
        mask = 1u | (uniform_slot ? 2u : 0u) | (coverage > 1e-4 ? 8u : 0u) |
               (adaptive ? 16u : 0u) | (guaranteed ? 32u : 0u) | (uint(round(priority * 65535.0)) << 16u);
    }

    bool issued = eligible && uniform_slot;
    if (adaptive)
    {
        // Fullscreen triangle, before any lane exits. Exchange the actual
        // eligibility and quantized score, never recompute the partner's ray.
        // An odd last row cannot donate a slot to an offscreen helper.
        const uint peer = QuadReadAcrossY(mask);
        if ((uint(pixel.y) ^ 1u) < height && (mask & peer & 1u) != 0u &&
                ((mask ^ peer) & 2u) != 0u && ((mask | peer) & 32u) == 0u &&
                (mask >> 16u) != (peer >> 16u))
        {
            issued = (mask >> 16u) > (peer >> 16u);
        }
    }
    if (capture)
        record_reflection_allocation(uint(pixel.y) * width + uint(pixel.x), mask | (issued ? 4u : 0u));
    return issued;
}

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
    const bool candidate = reflection_ray(position, int2(width, height), receiver, geometric, direction, smoothness);
    const float screen_quality = candidate ? saturate(screen.a / smoothness) : 0.0;
    const float world_gate = 1.0 - smoothstep(0.50, 0.85, screen_quality);
    const bool eligible = candidate && world_gate > 0.0;
    const bool issued = select_reflection(pixel, width, height, eligible);
    if (!eligible)
        return screen;

    ray_counter_add(18u);
    if (!issued)
    {
        // Stable unjittered inputs retain skipped pixels, including true misses.
        if ((indirect_work.w & 1u) != 0u)
            discard;
        return screen;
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
