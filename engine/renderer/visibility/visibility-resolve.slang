import frame.frame_data;
import frame.raster_surface;
import frame.surface_history;
import frame.primary_targets;
import materials.surface_eval;
import materials.pbr;
import materials.material_sampling;
import materials.material_layers;

import visibility.visibility_surface;

struct VisibilityTargets
{
    float4 shading_normal_roughness : SV_Target0;
    float4 geometric_normal : SV_Target1;
    float4 motion : SV_Target2;
    uint2 entity_id : SV_Target3;
};

VisibilityTargets ResolveVisibility(float4 pixel : SV_Position)
{
    RasterSurface input;
    SurfaceDerivatives derivatives;
    bool front_face;
    if (!reconstruct_visibility(pixel, input, derivatives, front_face))
    {
        discard;
    }
    VisibilityTargets output;
    output.shading_normal_roughness = float4(shading_normal(input.surface, front_face, derivatives),
            roughness_metallic(input.surface, derivatives).x);
    output.geometric_normal = surface_geometry(material_geometric_normal(input.surface, front_face, derivatives),
            input.surface.world, input.surface.position.xy, input.surface.position.z);
    output.motion = project_motion(input);
    output.entity_id = input.entity_id;
    return output;
}

PrimaryTargets ResolveVisibilityShared(float4 pixel : SV_Position)
{
    RasterSurface input;
    SurfaceDerivatives derivatives;
    bool front_face;
    if (!reconstruct_visibility(pixel, input, derivatives, front_face))
    {
        discard;
    }
    const EvaluatedMaterial material = evaluate_material(input.surface, front_face, derivatives);
    const bool physical_front = input.surface.emissive_sided.y == 2u ?
            dot(input.surface.normal, surface_view_direction(input.surface.world)) >= 0.0 :
            (input.surface.orientation >= 0.0 ? front_face : !front_face);
    PrimaryTargets output;
    output.shading_normal_roughness = float4(material.normal, material.roughness);
    output.geometric_normal = surface_geometry(material_geometric_normal(input.surface, front_face, derivatives),
            input.surface.world, input.surface.position.xy, input.surface.position.z);
    output.motion = project_motion(input);
    output.entity_id = input.entity_id;
    output.material_reference = pack_primary_reference(input.source_row, physical_front, material.base_color);
    output.coordinates = input.surface.uv;
    output.coat_normal = float4(material.pbr.coat_normal, pbr_tangent_angle(material.normal, material.pbr.tangent));
    output.vertex_modulation = input.surface.vertex_color;
    return output;
}
