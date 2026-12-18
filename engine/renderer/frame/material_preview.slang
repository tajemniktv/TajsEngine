#ifdef TAJS_PRIMARY_PREVIEW
import frame.primary_surface;
#else
import frame.surface_history;
import visibility.visibility_surface;
#endif
import frame.frame_data;
import frame.raster_surface;
import materials.surface_eval;

cbuffer MaterialPreviewOptions : register(b1)
{
    uint channel;
};

// Zero is background. Split the section-local triangle index into exact
// FP32 integers so high primitive bits survive capture on large meshes.
float4 preview_triangle(uint row, uint primitive)
{
    return float4(float(row + 1u), float(primitive & 0xffffu), float(primitive >> 16u), 1);
}

float4 preview_material(EvaluatedMaterial material)
{
    switch (channel)
    {
        case 0:
            return float4(material.base_color, 1);
        case 1:
            return float4(material.roughness.xxx, 1);
        case 2:
            return float4(material.metallic.xxx, 1);
        default:
            return float4(material.emission, 1);
    }
}

// IDs address the GPU material table for this publication. Reserve zero
// for uncovered pixels and keep the raw slot exact in the float target.
float4 preview_geometry(float depth, float3 world, float3 geometric, uint row)
{
    if (channel == 7u)
        return float4(camera_linear_depth(depth).xxx, 1);
    if (channel == 8u)
        return float4(world, 1);
    if (channel == 9u)
        return float4(geometric, 1);
    return float4(float(row + 1u), 0, 0, 1);
}

#ifndef TAJS_PRIMARY_PREVIEW
cbuffer PreviewRange : register(b2)
{
    uint first_primitive;
};

float4 preview_attribute(Surface input)
{
    if (channel == 4u)
        return float4(input.uv.xy, 0, 1);
    const float3 axis = channel == 5u ? input.normal : input.tangent.xyz;
    return float4(dot(axis, axis) > 1e-12 ? normalize(axis) : float3(0), channel == 5u ? 1 : input.tangent.w);
}

float4 MaterialPreview(Surface input, uint primitive : SV_PrimitiveID, bool front_face : SV_IsFrontFace) : SV_Target
{
    require_coverage(input, front_face);
    if (channel == 11u)
        return preview_triangle(input.source_row, first_primitive + primitive);
    if (channel >= 7u)
        return preview_geometry(input.position.z, input.world, material_geometric_normal(input, front_face), input.source_row);
    if (channel >= 4u) return preview_attribute(input);
    return preview_material(evaluate_material(input, front_face));
}

float4 VisibilityMaterial(float4 pixel : SV_Position) : SV_Target
{
    if (channel == 11u)
    {
        const uint2 hit = visibility_triangle(pixel);
        return preview_triangle(hit.x, hit.y);
    }
    RasterSurface input;
    SurfaceDerivatives derivatives;
    bool front_face;
    if (!reconstruct_visibility(pixel, input, derivatives, front_face))
        discard;
    if (channel >= 7u)
        return preview_geometry(input.surface.position.z, input.surface.world,
            material_geometric_normal(input.surface, front_face, derivatives), input.surface.source_row);
    if (channel >= 4u) return preview_attribute(input.surface);
    return preview_material(evaluate_material(input.surface, front_face, derivatives));
}

#else
float4 PrimaryMaterial(float4 pixel : SV_Position) : SV_Target
{
    if (channel >= 4u)
    {
        const int3 address = int3(pixel.xy, 0);
        const uint2 reference = primary_reference.Load(address);
        if (reference.x == 0u)
            discard;
        if (channel == 11u)
            return preview_triangle(reference.x - 1u, reference.y);
        if (channel <= 6u)
        {
            const float4 value = primary_coordinates.Load(address);
            if (channel == 4u)
                return float4(value.xy, 0, 1);
            return float4(dot(value.xyz, value.xyz) > 1e-12 ? normalize(value.xyz) : float3(0), value.w);
        }
        const float depth = primary_depth.Load(address);
        const float4 geometry = primary_geometric_normal.Load(address);
        return preview_geometry(depth, surface_position(pixel.xy, depth, geometry), normalize(geometry.xyz), reference.x - 1u);
    }
    PrimarySurface primary;
    if (!load_primary(int2(pixel.xy), primary))
        discard;
    return preview_material(primary_evaluated_material(primary));
}
#endif
