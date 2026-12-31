module primary_surface;

import frame.frame_data;
import materials.material_layers;
import geometry.scene_instance;
import materials.material_sampling;
import materials.pbr;
import materials.surface_eval;
import transport.ray_query;
import transport.ray_surface;

public Texture2D<uint2> primary_reference : register(t139);
public Texture2D<float4> primary_coordinates : register(t140);
public Texture2D<float4> primary_coat_normal : register(t141);
public Texture2D<float> primary_depth : register(t142);
public Texture2D<float4> primary_shading_normal : register(t143);
public Texture2D<float4> primary_vertex_modulation : register(t145);
public Texture2D<float4> primary_geometric_normal : register(t123);

public struct PrimarySurface
{
    public RayHit hit;
    public RaySurfaceMaterial material;
    public float3 uncoated_emission;
};

public bool load_primary(int2 pixel, out PrimarySurface output)
{
    output = {};
    const uint2 reference = primary_reference.Load(int3(pixel, 0));
    if (reference.x == 0u)
    {
        return false;
    }
    const uint row = reference.x - 1u;
    const GpuSurfaceMaterial source = scene_instances[row].material;
    const float4 uv = primary_coordinates.Load(int3(pixel, 0));
    const float4 normal = primary_shading_normal.Load(int3(pixel, 0));
    const float4 geometry = primary_geometric_normal.Load(int3(pixel, 0));
    const float3 geometric = normalize(geometry.xyz);
    const float4 coat_frame = primary_coat_normal.Load(int3(pixel, 0));
    const float3 coat_normal = coat_frame.xyz;
    const float depth = primary_depth.Load(int3(pixel, 0));
    const float3 world = surface_position(float2(pixel) + 0.5, depth, geometry);
    const float3 view = surface_view_direction(world);
    const float4 vertex_modulation = primary_vertex_modulation.Load(int3(pixel, 0));
    const LayerCoordinates coordinates = material_coordinates(uv, true);
    const GpuAdvancedMaterial advanced = advanced_materials[row];
    const SurfacePaint paint = sample_surface_paint(advanced, coordinates);
    const float3 base = material_color(paint, source.color_opacity.rgb * vertex_modulation.rgb,
            vertex_modulation.rgb, source.textures.x, coordinates);
    // The primary guide already carries painted roughness.
    const float metallic = material_roughness_metallic(paint, advanced, source.material_factors.xy, source.textures.y, coordinates).y;
    output.hit.position = world;
    output.hit.geometric_normal = geometric;
    output.hit.uv0 = uv.xy;
    output.hit.uv1 = uv.zw;
    output.hit.vertex_color = vertex_modulation;
    output.hit.distance = length(world - camera_position.xyz);
    output.hit.surface_row = row;
    output.hit.front_face = (reference.y & 1u) != 0u;
    output.material.geometric_normal = dot(geometric, view) >= 0.0 ? geometric : -geometric;
    // Decode and tilt already ran before packing. Only the choice of
    // horizon applies again when validating the quantized guides.
    const uint horizon = hemisphere_correction() & pbr_view_independent;
    const float3 shading = pbr_shading_normal(normal.xyz, output.material.geometric_normal, view, horizon);
    const float3 coat = pbr_shading_normal(coat_normal, output.material.geometric_normal, view, horizon);
    const float3 tangent = pbr_tangent_from_angle(normal.xyz, coat_frame.w);
    output.material.pbr = evaluate_layers(source.layers, base, normal.w, metallic, shading, coat, coordinates,
            row, float4(tangent, 1.0), true);
    output.uncoated_emission = lighting_needs_emission() ?
            material_base_emission(source.emission_cutoff.rgb, source.emissive_sided.x, coordinates) : float3(0.0);
    output.material.emission = pbr_emission(output.material.pbr, output.uncoated_emission, view);
    output.material.ao = material_occlusion(source.material_factors.w, source.textures.w, coordinates);
    return true;
}

public EvaluatedMaterial primary_evaluated_material(PrimarySurface primary)
{
    EvaluatedMaterial material;
    material.base_color = primary.material.pbr.base_color;
    material.roughness = primary.material.pbr.roughness;
    material.metallic = primary.material.pbr.metallic;
    material.normal = primary.material.pbr.normal;
    material.pbr = primary.material.pbr;
    material.emission = primary.uncoated_emission;
    material.ao = primary.material.ao;
    return material;
}
