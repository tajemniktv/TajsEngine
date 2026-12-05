import frame.raster_surface;
import materials.surface_eval;

cbuffer MaterialPreviewOptions : register(b1)
{
    uint channel;
};

float4 MaterialPreview(Surface input, bool front_face : SV_IsFrontFace) : SV_Target
{
    require_coverage(input, front_face);
    const EvaluatedMaterial material = evaluate_material(input, front_face);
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
