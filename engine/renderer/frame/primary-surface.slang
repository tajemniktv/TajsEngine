module primary_surface;

import frame.frame_data;
import materials.material_layers;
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
    public float ao;
    public float3 uncoated_emission;
};

float4 primary_sample(uint binding, float4 uv)
{
    return sample_material_texture_base_level(binding, texture_uv(binding, uv));
}

public float3 primary_world(float2 pixel, float depth)
{
    const float2 ndc = pixel * surface_controls.xy * float2(2.0, -2.0) + float2(-1.0, 1.0);
    const float4 world = mul(float4(ndc, depth, 1.0), surface_inverse_view_projection);
    return world.xyz / world.w;
}

public bool load_primary(int2 pixel, out PrimarySurface output)
{
    output = {};
    const uint2 reference = primary_reference.Load(int3(pixel, 0));
    if (reference.x == 0u)
    {
        return false;
    }
    const uint row = reference.x - 1u;
    const RayGpuMaterial source = ray_materials[row];
    const float4 uv = primary_coordinates.Load(int3(pixel, 0));
    const float4 normal = primary_shading_normal.Load(int3(pixel, 0));
    const float3 geometric = primary_geometric_normal.Load(int3(pixel, 0)).xyz;
    const float4 coat_frame = primary_coat_normal.Load(int3(pixel, 0));
    const float3 coat_normal = coat_frame.xyz;
    const float depth = primary_depth.Load(int3(pixel, 0));
    const float3 world = primary_world(float2(pixel) + 0.5, depth);
    const float3 view = normalize(camera_position.xyz - world);
    const float4 vertex_modulation = primary_vertex_modulation.Load(int3(pixel, 0));
    const MaskedSurfaceSample overlay = sample_masked_surface(advanced_materials[row], uv, true);
    const MaskedSurfaceSample overlay2 = sample_masked_surface2(advanced_materials[row], uv, true);
    const float4 modifiers = sample_paint_modifiers(advanced_materials[row], uv, true);
    const float3 base = modifiers.rgb * lerp(lerp(source.color_opacity.rgb * primary_sample(source.textures.x, uv).rgb, overlay.color,
            overlay.weight), overlay2.color, overlay2.weight) * vertex_modulation.rgb;
    const float metallic = lerp(lerp(saturate(source.material_factors.y * primary_sample(source.textures.y, uv).b),
            overlay.roughness_metallic.y, overlay.weight), overlay2.roughness_metallic.y, overlay2.weight);
    output.hit.position = world;
    output.hit.geometric_normal = geometric;
    output.hit.uv0 = uv.xy;
    output.hit.uv1 = uv.zw;
    output.hit.vertex_color = vertex_modulation;
    output.hit.distance = length(world - camera_position.xyz);
    output.hit.instance = row;
    output.hit.front_face = (reference.y & 1u) != 0u;
    output.material.geometric_normal = dot(geometric, view) >= 0.0 ? geometric : -geometric;
    const float3 shading = dot(normal.xyz, view) > 0.0 && dot(normal.xyz, output.material.geometric_normal) > 0.0 ? normal.xyz : output.material.geometric_normal;
    const float3 coat = dot(coat_normal, view) > 0.0 && dot(coat_normal, output.material.geometric_normal) > 0.0 ? coat_normal : output.material.geometric_normal;
    const float3 tangent = pbr_tangent_from_angle(normal.xyz, coat_frame.w);
    output.material.pbr = evaluate_layers(source.layers, base, normal.w, metallic, shading, coat, uv, true,
            row, float4(tangent, 1.0), true);
    output.uncoated_emission = max(0.0, source.emission_cutoff.rgb * primary_sample(source.emissive_sided.x, uv).rgb);
    output.material.emission = output.material.pbr.unlit ?
            base + (output.material.pbr.unlit_add_emission ? output.uncoated_emission : float3(0.0)) : output.uncoated_emission *
            pbr_coat_transmittance(output.material.pbr.coat, dot(coat, view));
    output.ao = lerp(1.0, primary_sample(source.textures.w, uv).r, source.material_factors.w);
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
    material.ao = primary.ao;
    return material;
}
