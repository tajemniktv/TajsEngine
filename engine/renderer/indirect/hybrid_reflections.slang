import frame.frame_data;
import frame.atmosphere_view;
import indirect.screen_reflection_trace;
import transport.ray_query;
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
    return material.emission + ray_surface_direct(hit, material, view, ray_surface_bias(hit.position),
            0u, composable_shadows_enabled()) +
            material_environment(material.pbr, view, composable_diffuse_indirect_enabled());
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

    const float hemisphere = dot(direction, geometric);
    const float bias = ray_surface_bias(receiver);
    const float3 origin = receiver +(geometric + direction) * bias;
    RayHit hit;
    if (!ray_nearest(origin, direction, bias, reflection_distance, hit))
    {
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
    const float4 screen = trace_screen_reflections(position, reflection_source);
    return trace_ray_reflection(position, all(isfinite(screen)) ? screen : float4(0.0));
}

float4 RayTracedReflections(float4 position : SV_Position) : SV_Target0
{
    return trace_ray_reflection(position, float4(0.0));
}
