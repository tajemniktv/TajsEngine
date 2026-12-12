import frame.frame_data;
import frame.raster_surface;
import frame.surface_history;
import materials.surface_eval;
import materials.material_sampling;
import materials.material_layers;

cbuffer IdentityRange : register(b2)
{
    uint first_primitive;
};

RasterSurface VisibilityVertex(Vertex input)
{
    return surface_vertex(input);
}

void require_visibility_coverage(RasterSurface input, bool front_face)
{
    require_coverage(input.surface, front_face);
    // A raster-assisted path frame uses the same deterministic coverage sample as
    // SurfaceProductsShared. Ordinary frames leave ordered view layers separate.
    if (surface_controls.w != 0.0 && material_is_blended(surface_layers(input.surface)))
    {
        const float opacity = saturate(input.surface.color_opacity.w * sample_alpha(input.surface.textures.x,
                texture_uv(input.surface.textures.x, input.surface.uv)));
        const uint2 pixel = uint2(input.surface.position.xy);
        if (opacity <= coverage_sample(pixel.x ^ coverage_hash(pixel.y) ^ coverage_hash(path_options.x + 1u) ^ coverage_hash(input.source_row)))
        {
            discard;
        }
    }
}

uint2 VisibilityIdentity(RasterSurface input, uint primitive : SV_PrimitiveID,
        bool front_face : SV_IsFrontFace) : SV_Target0
{
    require_visibility_coverage(input, front_face);
    // The stable source row survives compaction. Primitive IDs address the
    // original index buffer; bit 31 is reserved for raster front-face orientation.
    return uint2(input.source_row + 1u, (first_primitive + primitive) | (front_face ? 0x80000000u : 0u));
}

void VisibilityDepth(RasterSurface input, bool front_face : SV_IsFrontFace)
{
    require_visibility_coverage(input, front_face);
}
