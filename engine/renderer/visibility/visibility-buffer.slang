import frame.raster_surface;
import materials.surface_eval;

cbuffer IdentityRange : register(b2)
{
    uint first_primitive;
};

Coverage VisibilityVertex(Vertex input)
{
    return surface_coverage(instance_surface(input));
}

uint2 VisibilityIdentity(Coverage input, uint primitive : SV_PrimitiveID,
        bool front_face : SV_IsFrontFace) : SV_Target0
{
    require_primary_coverage(input, front_face, first_primitive + primitive);
    // The stable source row survives compaction. Primitive IDs address the
    // original index buffer; bit 31 is reserved for raster front-face orientation.
    return uint2(input.source_row + 1u, (first_primitive + primitive) | (front_face ? 0x80000000u : 0u));
}

void VisibilityDepth(Coverage input, bool front_face : SV_IsFrontFace, uint primitive : SV_PrimitiveID)
{
    require_primary_coverage(input, front_face, first_primitive + primitive);
}
