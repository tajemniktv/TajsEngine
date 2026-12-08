import frame.primary_surface;
import materials.surface_eval;

cbuffer PrimaryMaterialOptions : register(b1)
{
    uint material_mode;
};

float4 PrimaryMaterial(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    PrimarySurface primary;
    if (!load_primary(int2(position.xy), primary))
    {
        discard;
    }
    const EvaluatedMaterial material = primary_evaluated_material(primary);
    if (material_mode == 0u)
    {
        return float4(material.base_color, 1.0);
    }
    if (material_mode == 1u)
    {
        return float4(material.roughness.xxx, 1.0);
    }
    if (material_mode == 2u)
    {
        return float4(material.metallic.xxx, 1.0);
    }
    return float4(material.emission, 1.0);
}
