import frame.frame_data;
import frame.raster_surface;
import materials.surface_eval;
import frame.surface_visibility;
import emitters.lights;

cbuffer ShadowFilter : register(b1)
{
    float filter_scale;
};

#ifdef TAJS_SHADOW_RECEIVER
[earlydepthstencil]
#endif
float SoftVisibility(Surface input, bool front_face : SV_IsFrontFace) : SV_Target
{
    require_coverage(input, front_face);
    if (!directional_shadows_enabled())
    {
        return 1.0;
    }
    return directional_surface_visibility(input.world, material_geometric_normal(input, front_face), 0u, 2u, filter_scale,
            material_vertex_normal(input, front_face), input.position.xy);
}
