module primary_targets;

public uint2 pack_primary_reference(uint row, bool front_face, float3 base_color)
{
    // One physical-face bit and a compact albedo guide share the existing word.
    const uint3 color = uint3(round(saturate(base_color) * 1023.0));
    return uint2(row + 1u, (front_face ? 1u : 0u) | (color.r << 1u) | (color.g << 11u) | (color.b << 21u));
}

public float3 primary_reference_albedo(uint2 reference)
{
    return float3((reference.y >> 1u) & 1023u, (reference.y >> 11u) & 1023u,
            (reference.y >> 21u) & 1023u) / 1023.0;
}

public struct PrimaryTargets
{
    public float4 shading_normal_roughness : SV_Target0;
    public float4 geometric_normal : SV_Target1;
    public float4 motion : SV_Target2;
    public uint2 entity_id : SV_Target3;
    public uint2 material_reference : SV_Target4;
    public float4 coordinates : SV_Target5;
    public float4 coat_normal : SV_Target6;
    public float4 vertex_modulation : SV_Target7;
};
