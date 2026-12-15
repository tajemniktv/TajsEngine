import frame.frame_data;
import frame.raster_surface;
import frame.surface_history;
import materials.material_layers;
import materials.surface_eval;
import visibility.visibility_surface;
import emitters.direct_sampling;
import shadows.local_shadow_maps;
import shadows.local_shadow_rays;
import transport.ray_query;
import diagnostics.shadow_receiver;

cbuffer LocalShadowOptions : register(b1)
{
    uint use_local_maps;
    uint back_transmission;
};

// Retain the exact receiver interpolation, geometric normal and coverage of
// the lighting draw. A depth reconstruction changes bias on grazing surfaces.
// This pass only estimates blockage. The BSDF and ray/map blend stay in lighting.
uint2 local_blockers(Surface input, float3 normal)
{
    const GpuMaterialLayers layers = surface_layers(input);
    if (material_is_unlit(layers))
        return 0u;
    const bool back = material_uses_hair(layers) ? direct_specular_enabled() : back_transmission != 0u;
    const float weight = shadow_ray_weight(input.world, 1u);
    const float bias = world_ray_bias(input.world);
    const uint4 tile = receiver_tile(input.position.xy);
    DirectLightSampler samples = direct_light_sampler(input.world);
    AnalyticLightSample candidate;
    uint2 blockers = 0u;
    [loop] while (next_direct_light(samples, candidate, false, false, tile))
    {
        if (candidate.light.shadows == 0u)
            continue;
        const bool front = dot(normal, candidate.direction) > 0.0;
        if (!front && !back)
            continue;
        if (use_local_maps != 0u && weight == 0.0)
        {
            // Only projection validity is live here. The lighting pass owns
            // depth filtering and the fallback for a missing replacement.
            bool covered, missing, deferred;
            uint region;
            raster_local_visibility(candidate.light, input.world, front ? normal : -normal,
                    candidate.direction, 0u, covered, missing, region, deferred);
            if (covered || missing)
                continue;
        }
        ShadowEvidence evidence = {};
        if (trace_local_blocker(input.world, normal, candidate, bias, evidence))
            blockers |= local_shadow_bit(candidate.row);
    }
    return blockers;
}

[earlydepthstencil]
uint2 RasterLocalShadowMask(Surface input, bool front_face : SV_IsFrontFace) : SV_Target
{
    require_coverage(input, front_face);
    return local_blockers(input, material_geometric_normal(input, front_face));
}

uint2 VisibilityLocalShadowMask(float4 pixel : SV_Position) : SV_Target
{
    RasterSurface input;
    SurfaceDerivatives derivatives;
    bool front_face;
    if (!reconstruct_visibility(pixel, input, derivatives, front_face))
        return 0u;
    return local_blockers(input.surface, material_geometric_normal(input.surface, front_face, derivatives));
}
