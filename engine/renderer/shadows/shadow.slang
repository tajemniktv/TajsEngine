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

Surface ShadowVertex(Vertex input)
{
    Surface surface = instance_surface(input, false);
    surface.position = mul(float4(surface.world, 1.0), light_view_projection);
    return surface;
}

void ShadowCoverage(Surface input, bool front_face : SV_IsFrontFace)
{
    require_coverage(input, front_face);
    if (material_is_blended(surface_layers(input)))
    {
        const float opacity = saturate(input.color_opacity.w * sample_alpha(input.textures.x,
                texture_uv(input.textures.x, input.uv)));
        const uint2 pixel = uint2(input.position.xy);
        // Stable stochastic coverage lets a filtered shadow preserve fractional opacity.
        if (opacity <= coverage_sample(pixel.x ^ coverage_hash(pixel.y)))
        {
            discard;
        }
    }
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
