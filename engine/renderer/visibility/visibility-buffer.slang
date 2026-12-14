import frame.raster_surface;
import frame.surface_history;
import materials.surface_eval;

cbuffer IdentityRange : register(b2)
{
    uint first_primitive;
};

RasterSurface VisibilityVertex(Vertex input)
{
    return surface_vertex(input);
}

uint2 VisibilityIdentity(RasterSurface input, uint primitive : SV_PrimitiveID,
        bool front_face : SV_IsFrontFace) : SV_Target0
{
    require_primary_coverage(input.surface, front_face);
    // The stable source row survives compaction. Primitive IDs address the
    // original index buffer; bit 31 is reserved for raster front-face orientation.
    return uint2(input.surface.source_row + 1u, (first_primitive + primitive) | (front_face ? 0x80000000u : 0u));
}

void VisibilityDepth(RasterSurface input, bool front_face : SV_IsFrontFace)
{
    require_primary_coverage(input.surface, front_face);
}
