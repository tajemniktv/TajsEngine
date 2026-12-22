import frame.frame_data;
import emitters.environment;
import frame.raster_surface;
import frame.atmosphere_view;
import frame.surface_lighting;
import frame.surface_history;
import frame.surface_visibility;
import materials.surface_eval;
import materials.material_layers;
import materials.material_sampling;
import materials.environment_lighting;
import materials.pbr;
import transport.ray_query;

Texture2D<float> opaque_depth : register(t1);
Texture2D<float4> opaque_radiance : register(t136);

cbuffer ViewLayerOptions : register(b1)
{
    uint trace_shadows;
    uint filter_shadows;
    uint local_shadow_maps;
    float filter_scale;
};

float2 refracted_pixel(Surface input, PbrSurface material, float3 view, float ior)
{
    if (material.thickness_m <= 0.0)
    {
        return input.position.xy;
    }
    const float3 direction = refract(-view, material.normal, 1.0 / max(ior, 1.0));
    const float3 exit_world = input.world + direction *
            (material.thickness_m / max(abs(dot(direction, material.normal)), 0.1));
    const float4 entrance = mul(float4(input.world, 1.0), view_projection);
    const float4 exit_clip = mul(float4(exit_world, 1.0), view_projection);
    if (entrance.w <= 1e-6 || exit_clip.w <= 1e-6)
    {
        return input.position.xy;
    }
    return input.position.xy + (exit_clip.xy / exit_clip.w - entrance.xy / entrance.w) *
            float2(0.5, -0.5) / surface_controls.xy;
}

// Opaque surfaces supply the already attenuated screen image. A miss is a
// transmission query, independently of whether camera misses show the sky.
float3 refraction_tap(float2 pixel, float2 size)
{
    pixel = clamp(pixel, 0.5, size - 0.5);
    // Plain backgrounds already store this value when both roles are visible.
    // Procedural camera-only discs and stars never enter a lighting sample.
    if ((!visible_background_enabled() || !environment_lighting_enabled() || sky_night_controls.z != 0.0) &&
            opaque_depth.Load(int3(int2(pixel), 0)) >= 1.0)
    {
        if (!environment_lighting_enabled())
            return 0.0;
        pixel = floor(pixel) + 0.5;
        const float3 origin = camera_clip_distances.z != 0.0 ? view_world_position(pixel, 0.0) : camera_position.xyz;
        const float3 direction = normalize(view_world_position(pixel, 0.5) - origin);
        return view_atmosphere(environment_radiance(direction), origin, direction, -1.0);
    }
    return opaque_radiance.SampleLevel(point_clamp, pixel / size, 0).rgb;
}

float3 refraction_source(float2 pixel, float2 original_pixel, float receiver_depth, float blur)
{
    uint width, height;
    opaque_radiance.GetDimensions(width, height);
    const float2 size = float2(width, height);
    if (any(pixel < 0.5) || any(pixel > size - 0.5) ||
            opaque_depth.Load(int3(int2(clamp(pixel, 0.5, size - 0.5)), 0)) < receiver_depth)
    {
        pixel = original_pixel;
    }
    float3 color = refraction_tap(pixel, size);
    if (blur > 0.5)
    {
        const float2 offset = float2(blur, 0.0);
        color = (2.0 * color +
                refraction_tap(pixel + offset.xy, size) +
                refraction_tap(pixel - offset.xy, size) +
                refraction_tap(pixel + offset.yx, size) +
                refraction_tap(pixel - offset.yx, size)) / 6.0;
    }
    return color;
}

float3 screen_transmission(Surface input, PbrSurface material, float3 view)
{
    material.scatter_volume = false;
    const float nv = saturate(dot(material.normal, view));
    const float3 direction = refract(-view, material.normal, 1.0 / max(material.ior, 1.0));
    const float3 weight = pbr_specular_transmission(material) * (1.0 - material.metallic) *
            pbr_specular_transmittance(material, nv) *
            pbr_substrate_transmittance(material, view, direction);
    if (!any(weight > 0.0))
    {
        return 0.0;
    }
    const float blur = material.roughness * material.roughness *
            min(1.0 / surface_controls.x, 1.0 / surface_controls.y) * 0.015;
    float3 transmitted = refraction_source(refracted_pixel(input, material, view, material.ior),
            input.position.xy, input.position.z, blur);
    if (material.dispersion > 0.0 && material.thickness_m > 0.0)
    {
        const float spread = (material.ior - 1.0) * 0.025 * material.dispersion;
        transmitted.r = refraction_source(refracted_pixel(input, material, view, max(material.ior - spread, 1.0)),
                input.position.xy, input.position.z, blur).r;
        transmitted.b = refraction_source(refracted_pixel(input, material, view, material.ior + spread),
                input.position.xy, input.position.z, blur).b;
    }
    const float3 tint = material.thickness_m > 0.0 ? material_slab_attenuation(material, direction) : material.base_color;
    return transmitted * tint * weight;
}

struct ViewLayerTargets
{
    float4 radiance : SV_Target0;
    uint2 entity_id : SV_Target1;
};

float require_view_layer_coverage(Surface input, bool front_face)
{
    require_coverage(input, front_face);
    const GpuMaterialLayers layers = surface_layers(input);
    const float opacity = material_is_blended(layers) ? saturate(input.color_opacity.w *
            sample_alpha(input.textures.x, texture_uv(input.textures.x, input.uv))) : 1.0;
    if (opacity <= 0.0)
    {
        discard;
    }
    return opacity;
}

void ViewLayerDepth(RasterSurface raster, bool front_face : SV_IsFrontFace)
{
    require_view_layer_coverage(raster.surface, front_face);
}

ViewLayerTargets ShadeViewLayer(RasterSurface raster, bool front_face : SV_IsFrontFace)
{
    const Surface input = raster.surface;
    const float opacity = require_view_layer_coverage(input, front_face);
    const EvaluatedMaterial material = evaluate_material(input, front_face, surface_emission_enabled());
    const float3 normal = material_geometric_normal(input, front_face);
    // A view layer has its own receiver. The opaque shadow mask cannot
    // answer its queries. Map-only and unshadowed variants need no ray stack.
#ifdef TAJS_NO_LOCAL_SHADOW_RAYS
    const uint trace = 0u;
#else
    const uint trace = trace_shadows;
#endif
    const float visibility = analytic_lighting_enabled() && !material.pbr.unlit ?
            directional_surface_visibility(input.world, normal, trace, filter_shadows, filter_scale,
                    material_vertex_normal(input, front_face)) : 1.0;
    float3 radiance = shade_surface(input, material, normal, visibility, 1.0,
            trace, filter_shadows, local_shadow_maps, 0u, true).lighting.rgb;
    if (!transmission_enabled() || material.pbr.unlit || pbr_specular_transmission(material.pbr) == 0.0)
    {
        radiance = apply_surface_atmosphere(radiance, input.position.xy, input.world);
    }
    else
    {
        // The opaque source already contains camera haze. Attenuate only the
        // radiance originating at the refractive surface.
        radiance *= surface_atmosphere_transmittance(input.position.xy, input.position.z);
        radiance += screen_transmission(input, material.pbr, surface_view_direction(input.world));
    }
    ViewLayerTargets output;
    output.radiance = float4(radiance * opacity, opacity);
    output.entity_id = raster.entity_id;
    return output;
}
