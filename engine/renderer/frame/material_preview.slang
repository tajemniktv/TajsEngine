#ifdef TAJS_PRIMARY_PREVIEW
import frame.primary_surface;
#else
import frame.surface_history;
import visibility.visibility_surface;
#endif
import frame.raster_surface;
import materials.surface_eval;

cbuffer MaterialPreviewOptions : register(b1)
{
    uint channel;
};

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

#ifndef TAJS_PRIMARY_PREVIEW
float4 preview_attribute(Surface input)
{
    if (channel == 4u)
        return float4(input.uv.xy, 0, 1);
    const float3 axis = channel == 5u ? input.normal : input.tangent.xyz;
    return float4(dot(axis, axis) > 1e-12 ? normalize(axis) : float3(0), channel == 5u ? 1 : input.tangent.w);
}

float4 MaterialPreview(Surface input, bool front_face : SV_IsFrontFace) : SV_Target
{
    require_coverage(input, front_face);
    if (channel >= 4u) return preview_attribute(input);
    return preview_material(evaluate_material(input, front_face));
}

float4 VisibilityMaterial(float4 pixel : SV_Position) : SV_Target
{
    RasterSurface input;
    SurfaceDerivatives derivatives;
    bool front_face;
    if (!reconstruct_visibility(pixel, input, derivatives, front_face))
        discard;
    if (channel >= 4u) return preview_attribute(input.surface);
    return preview_material(evaluate_material(input.surface, front_face, derivatives));
}

#else
float4 PrimaryMaterial(float4 pixel : SV_Position) : SV_Target
{
    PrimarySurface primary;
    if (!load_primary(int2(pixel.xy), primary))
        discard;
    return preview_material(primary_evaluated_material(primary));
}
#endif
