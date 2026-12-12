import frame.frame_data;
import frame.raster_surface;
import frame.surface_history;
import frame.primary_targets;
import materials.surface_eval;
import materials.material_sampling;
import materials.material_layers;
import materials.pbr;

RasterSurface SurfaceVertex(Vertex input)
{
    return surface_vertex(input);
}

struct SurfaceTargets
{
    float4 shading_normal_roughness : SV_Target0;
    float4 geometric_normal : SV_Target1;
    float4 motion : SV_Target2;
    uint2 entity_id : SV_Target3;
};

SurfaceTargets SurfaceProducts(RasterSurface input, bool front_face : SV_IsFrontFace)
{
    require_coverage(input.surface, front_face);
    SurfaceTargets output;
    output.shading_normal_roughness = float4(shading_normal(input.surface, front_face),
            roughness_metallic(input.surface).x);
    output.geometric_normal = surface_geometry(material_geometric_normal(input.surface, front_face),
            input.surface.world, input.surface.position.xy, input.surface.position.z);
    output.motion = project_motion(input);
    output.entity_id = input.entity_id;
    return output;
}

PrimaryTargets SurfaceProductsShared(RasterSurface input, bool front_face : SV_IsFrontFace)
{
    require_coverage(input.surface, front_face);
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
    const EvaluatedMaterial material = evaluate_material(input.surface, front_face);
    const float3 geometric = material_geometric_normal(input.surface, front_face);
    const bool physical_front = input.surface.emissive_sided.y == 2u ?
            dot(input.surface.normal, surface_view_direction(input.surface.world)) >= 0.0 :
            (input.surface.orientation >= 0.0 ? front_face : !front_face);
    PrimaryTargets output;
    output.shading_normal_roughness = float4(material.normal, material.roughness);
    output.geometric_normal = surface_geometry(geometric, input.surface.world, input.surface.position.xy, input.surface.position.z);
    output.motion = project_motion(input);
    output.entity_id = input.entity_id;
    output.material_reference = pack_primary_reference(input.source_row, physical_front, material.base_color);
    output.coordinates = input.surface.uv;
    output.coat_normal = float4(material.pbr.coat_normal, pbr_tangent_angle(material.normal, material.pbr.tangent));
    output.vertex_modulation = input.surface.vertex_color;
    return output;
}
