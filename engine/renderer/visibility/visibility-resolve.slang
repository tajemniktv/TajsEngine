import frame.surface_history;
import frame.primary_targets;
import materials.surface_eval;
import visibility.visibility_surface;

SurfaceTargets ResolveVisibility(float4 pixel : SV_Position)
{
    RasterSurface input;
    SurfaceDerivatives derivatives;
    bool front_face;
    if (!reconstruct_visibility(pixel, input, derivatives, front_face))
    {
        discard;
    }
    return raster_guides(input, front_face, derivatives);
}

PrimaryTargets ResolveVisibilityShared(float4 pixel : SV_Position)
{
    RasterSurface input;
    SurfaceDerivatives derivatives;
    bool front_face;
    if (!reconstruct_visibility(pixel, input, derivatives, front_face))
    {
        discard;
    }
    return raster_primary(input, front_face, derivatives);
}
