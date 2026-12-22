import frame.frame_data;
import frame.raster_surface;
import materials.surface_eval;
import frame.surface_visibility;
import materials.material_sampling;
import materials.material_layers;
import emitters.lights;

cbuffer ShadowFilter : register(b1)
{
    float filter_scale;
};

Coverage ShadowVertex(Vertex input)
{
    Surface surface = instance_surface(input, false);
    surface.position = mul(float4(surface.world, 1.0), light_view_projection);
    return surface_coverage(surface);
}

void ShadowCoverage(Coverage input, bool front_face : SV_IsFrontFace, uint primitive : SV_PrimitiveID)
{
    require_coverage(input, front_face);
    // Keep the sample stable when a cached map is redrawn.
    require_sampled_coverage(input, primitive, 0u);
}

#ifdef TAJS_SHADOW_RECEIVER
[earlydepthstencil]
#endif
float HardVisibility(Surface input, bool front_face : SV_IsFrontFace) : SV_Target
{
    require_coverage(input, front_face);
    if (!directional_shadows_enabled())
    {
        return 1.0;
    }
    return directional_surface_visibility(input.world, material_geometric_normal(input, front_face), 0u, 0u, filter_scale,
            material_vertex_normal(input, front_face), input.position.xy);
}

#ifdef TAJS_SHADOW_RECEIVER
[earlydepthstencil]
#endif
float FilteredVisibility(Surface input, bool front_face : SV_IsFrontFace) : SV_Target
{
    require_coverage(input, front_face);
    if (!directional_shadows_enabled())
    {
        return 1.0;
    }
    return directional_surface_visibility(input.world, material_geometric_normal(input, front_face), 0u, 1u, filter_scale,
            material_vertex_normal(input, front_face), input.position.xy);
}
