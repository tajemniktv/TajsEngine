import frame.frame_data;
import indirect.screen_reflection_trace;
import transport.ray_query;
import transport.ray_surface;
import emitters.environment;
import materials.pbr;

Texture2D<float4> reflection_source : register(t125);
Texture2D<float4> reflection_geometric_normal : register(t123);

float3 reflected_surface_radiance(RayHit hit, float3 view) {
    const RaySurfaceMaterial material = ray_surface_material(hit, view);
    float3 ambient;
    if (environment_controls.w != 0.0) {
        const float nv = saturate(dot(material.normal, view));
        const float3 diffuse = material.base_color * (1.0 - material.metallic) *
            filtered_environment(material.normal, 0.85) * pbr_dielectric_transmittance(nv);
        const float3 f0 = pbr_normal_reflectance(material.base_color, material.metallic);
        const float3 fresnel = lerp(f0, float3(1.0), pbr_schlick_weight(nv));
        const float3 specular = filtered_environment(reflect(-view, material.normal), material.roughness) * fresnel;
        ambient = diffuse + specular;
    } else {
        ambient = pbr_ambient_light(material.base_color, material.roughness, material.metallic, material.normal, view,
                                    float3(0.14, 0.13, 0.12), float3(0.23, 0.28, 0.36));
    }
    return material.emission + ray_surface_direct(hit, material, view) + ambient;
}

float4 HybridReflections(float4 position : SV_Position) : SV_Target0 {
    const float4 traced_screen = trace_screen_reflections(position, reflection_source);
    const float4 screen = all(isfinite(traced_screen)) ? traced_screen : 0.0;
    if (path_options.z == 0u) {
        return screen;
    }
    uint width, height;
    pass_input.GetDimensions(width, height);
    const int2 pixel = int2(position.xy);
    float3 receiver;
    float4 geometry;
    if (!reflection_surface(pixel, int2(width, height), receiver, geometry)) {
        return screen;
    }

    const float smoothness = 1.0 - smoothstep(0.45, 0.8, geometry.w);
    if (smoothness <= 0.0 || reflection_distance <= 0.0) {
        return screen;
    }
    const float screen_quality = saturate(screen.a / smoothness);
    const float world_gate = 1.0 - smoothstep(0.50, 0.85, screen_quality);
    if (world_gate <= 0.0) {
        return screen;
    }

    const float3 view = ray_surface_normalize(camera_position.xyz - receiver, 0.0);
    if (dot(view, geometry.xyz) <= 0.0) {
        return screen;
    }
    const float3 geometric = ray_surface_normalize(reflection_geometric_normal.Load(int3(pixel, 0)).xyz,
                                                   geometry.xyz);
    const float3 direction = reflect(-view, geometry.xyz);
    const float hemisphere = dot(direction, geometric);
    if (hemisphere <= 0.0) {
        return screen;
    }
    const float bias = ray_surface_bias(receiver);
    const float3 origin = receiver + (geometric + direction) * bias;
    RayHit hit;
    if (!ray_nearest(origin, direction, bias, reflection_distance, hit)) {
        // The base lighting already resolves the environment when neither geometry source hits.
        return screen;
    }

    const float range_fade = 1.0 - smoothstep(0.72 * reflection_distance, reflection_distance, hit.distance);
    const float world_weight = max(smoothness - screen.a, 0.0) * world_gate * range_fade *
                               smoothstep(0.0, 0.08, hemisphere);
    if (world_weight <= 0.0) {
        return screen;
    }
    const float3 world = reflected_surface_radiance(hit, -direction);
    if (!all(isfinite(world))) {
        return screen;
    }

    // Keep the screen contribution and spend only its remaining confidence budget on the world hit.
    // The preview multiplies scene-linear radiance by confidence, so return a weighted straight color.
    const float confidence = screen.a + world_weight;
    const float3 radiance = (screen.rgb * screen.a + max(world, 0.0) * world_weight) / confidence;
    return float4(radiance, saturate(confidence));
}
