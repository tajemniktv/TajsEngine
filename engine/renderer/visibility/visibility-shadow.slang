import frame.raster_surface;
import frame.surface_history;
import frame.surface_visibility;
import materials.surface_eval;
import visibility.visibility_surface;

cbuffer MapVisibilityOptions : register(b1)
{
    uint filter_mode;
    float filter_scale;
};

float ResolveMapVisibility(float4 pixel : SV_Position) : SV_Target
{
    // VisibilityIdentity has already tested coverage. Only the winning
    // triangle supplies the shadow receiver, including its own derivatives.
    RasterSurface input;
    SurfaceDerivatives derivatives;
    bool front_face;
    float3 shadow_position;
    uint projection_source;
    if (!reconstruct_visibility(pixel, input, derivatives, front_face, shadow_position, projection_source))
        return 1.0;
    return directional_surface_visibility(shadow_position,
            material_geometric_normal(input.surface, front_face, derivatives), 0u, filter_mode, filter_scale,
            material_vertex_normal(input.surface, front_face, derivatives), pixel.xy, projection_source);
}
