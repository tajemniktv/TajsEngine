module primary_targets;

import frame.frame_data;
import frame.raster_surface;
import frame.surface_history;
import materials.pbr;
import materials.surface_eval;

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

public struct SurfaceTargets
{
    public float4 shading_normal_roughness : SV_Target0;
    public float4 geometric_normal : SV_Target1;
    public float4 motion : SV_Target2;
    public uint2 entity_id : SV_Target3;
};

public struct PrimaryTargets
{
    public SurfaceTargets guides;
    public uint2 material_reference : SV_Target4;
    public float4 coordinates : SV_Target5;
    public float4 coat_normal : SV_Target6;
    public float4 vertex_modulation : SV_Target7;
};

// All primary providers emit the same surface guides. Position is a pixel
// center and device depth. Geometry stores the signed plane residual.
public SurfaceTargets surface_guides(float3 world, float3 position, float3 geometric, float3 normal,
        float roughness, uint2 entity_id, float4 previous_clip, uint has_previous)
{
    SurfaceTargets output;
    output.shading_normal_roughness = float4(normal, roughness);
    output.geometric_normal = surface_geometry(geometric, world, position.xy, position.z);
    output.motion = project_motion(position.xy, previous_clip, has_previous);
    output.entity_id = entity_id;
    return output;
}

public PrimaryTargets pack_primary(SurfaceTargets guides, uint source_row, bool front_face,
        float4 uv, float4 vertex_color, PbrSurface material)
{
    PrimaryTargets output;
    output.guides = guides;
    output.material_reference = pack_primary_reference(source_row, front_face, material.base_color);
    output.coordinates = uv;
    output.coat_normal = float4(material.coat_normal, pbr_tangent_angle(material.normal, material.tangent));
    output.vertex_modulation = vertex_color;
    return output;
}

// Guide-only consumers need no optical layer evaluation. Visibility
// reconstruction supplies explicit gradients for the same material calls.
public SurfaceTargets raster_guides(RasterSurface input, bool front_face, SurfaceDerivatives derivatives,
        bool need_shading_normal = true)
{
    const Surface surface = input.surface;
    float4 guide = 0.0;
    if (need_shading_normal)
        guide = material_normal_roughness_guide(surface, front_face, derivatives);
    return surface_guides(surface.world, surface.position.xyz, material_geometric_normal(surface, front_face, derivatives),
            guide.xyz, guide.w, input.entity_id, input.previous_clip, input.has_previous);
}

public PrimaryTargets raster_primary(RasterSurface input, bool front_face, SurfaceDerivatives derivatives)
{
    const Surface surface = input.surface;
    const EvaluatedMaterial material = evaluate_material(surface, front_face, derivatives);
    const bool physical_front = surface.emissive_sided.y == 2u ?
            dot(surface.normal, surface_view_direction(surface.world)) >= 0.0 :
            (surface.orientation >= 0.0 ? front_face : !front_face);
    const SurfaceTargets guides = surface_guides(surface.world, surface.position.xyz,
            material_geometric_normal(surface, front_face, derivatives), material.normal, material.roughness,
            input.entity_id, input.previous_clip, input.has_previous);
    return pack_primary(guides, surface.source_row, physical_front, surface.uv, surface.vertex_color, material.pbr);
}
