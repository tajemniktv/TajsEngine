import frame.raster_surface;
import frame.surface_history;
import frame.primary_targets;
import materials.surface_eval;

RasterSurface SurfaceVertex(Vertex input)
{
    return surface_vertex(input);
}

SurfaceTargets SurfaceProducts(RasterSurface input, bool front_face : SV_IsFrontFace)
{
    require_coverage(input.surface, front_face);
    return raster_guides(input, front_face, raster_derivatives(input.surface));
}

PrimaryTargets SurfaceProductsShared(RasterSurface input, bool front_face : SV_IsFrontFace, uint primitive : SV_PrimitiveID)
{
    require_primary_coverage(surface_coverage(input.surface), front_face, primitive);
    return raster_primary(input, front_face, raster_derivatives(input.surface));
}
