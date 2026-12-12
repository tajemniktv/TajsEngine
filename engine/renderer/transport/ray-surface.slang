module ray_surface;

import frame.frame_data;
import emitters.lights;
import materials.material_sampling;
import materials.material_layers;
import materials.bump_map;
import materials.pbr;
import transport.ray_query;

public struct RaySurfaceMaterial
{
    public float3 emission;
    public float3 geometric_normal;
    public PbrSurface pbr;
};

public float3 ray_surface_normalize(float3 vector, float3 fallback)
{
    const float length_squared = dot(vector, vector);
    return isfinite(length_squared) && length_squared > 1e-20 ? vector * rsqrt(
            length_squared) : fallback;
}

float4 ray_surface_texture(uint binding, RayHit hit)
{
    const float2 uv = texture_uv(binding, float4(hit.uv0, hit.uv1));
    return sample_material_texture_base_level(binding, uv);
}

float3 ray_surface_vertex_normal(uint packed, float3x3 world_to_local)
{
    // Match instance_surface: transform and normalize each vertex before
    // interpolation. Normalizing only the final sum changes a smooth normal
    // field under nonuniform instance scale. Missing normals stay zero so the
    // final interpolated normal can retain its geometric fallback.
    return ray_surface_normalize(mul(world_to_local, ray_unpack_normal(packed, 0.0)), 0.0);
}

float3 ray_surface_normal(RayHit hit, float3 geometric)
{
    const RayGeometryTriangle triangle = ray_triangles[hit.triangle];
    const float3x3 world_to_local =(float3x3) ray_instances[hit.instance].world_to_local;
    const float3 a = ray_surface_vertex_normal(triangle.normal_a, world_to_local);
    const float3 b = ray_surface_vertex_normal(triangle.normal_b, world_to_local);
    const float3 c = ray_surface_vertex_normal(triangle.normal_c, world_to_local);
    const float3 source_normal = a + hit.barycentrics.x *(b - a) + hit.barycentrics.y *(c - a);
    const float3 normal = ray_surface_normalize(source_normal, geometric);
    return dot(normal, geometric) >= 0.0 ? normal : -normal;
}

bool ray_surface_transform(RayHit hit, out float3x3 local_to_world)
{
    const float3x3 world_to_local =(float3x3) ray_instances[hit.instance].world_to_local;
    const float3 cofactor_x = cross(world_to_local[1], world_to_local[2]);
    const float3 cofactor_y = cross(world_to_local[2], world_to_local[0]);
    const float3 cofactor_z = cross(world_to_local[0], world_to_local[1]);
    const float determinant = dot(world_to_local[0], cofactor_x);
    if (determinant == 0.0 || !isfinite(determinant))
    {
        local_to_world = 0.0;
        return false;
    }
    local_to_world = transpose(float3x3(cofactor_x, cofactor_y,
                    cofactor_z)) / determinant;
    return true;
}

float3 ray_surface_bump(RayHit hit, float3 normal, GpuAdvancedMaterial advanced)
{
    const uint binding = advanced.scatter_maps.w;
    if (binding == 0u || advanced.scatter_retroreflection.w == 0.0) { return normal; }
    float3x3 local_to_world;
    if (!ray_surface_transform(hit, local_to_world)) { return normal; }
    const RayGeometryTriangle triangle = ray_triangles[hit.triangle];
    const float3x3 world_to_local = (float3x3) ray_instances[hit.instance].world_to_local;
    const float3 a = ray_surface_vertex_normal(triangle.normal_a, world_to_local);
    const float3 b = ray_surface_vertex_normal(triangle.normal_b, world_to_local);
    const float3 c = ray_surface_vertex_normal(triangle.normal_c, world_to_local);
    const float3 source_normal = a + hit.barycentrics.x * (b - a) + hit.barycentrics.y * (c - a);
    const bool second_uv = texture_uses_second_uv(binding);
    const float2 uv_a = second_uv ? triangle.uv1_a : triangle.uv0_a;
    const float2 uv_b = second_uv ? triangle.uv1_b : triangle.uv0_b;
    const float2 uv_c = second_uv ? triangle.uv1_c : triangle.uv0_c;
    const float orientation = dot(source_normal, normal) >= 0.0 ? 1.0 : -1.0;
    return material_bump_normal(binding, advanced.scatter_retroreflection.w * orientation,
            transform_texture_uv(binding, second_uv ? hit.uv1 : hit.uv0), normal,
            mul(triangle.b - triangle.a, local_to_world), mul(triangle.c - triangle.a, local_to_world),
            bump_normal_derivative(source_normal, b - a, normal),
            bump_normal_derivative(source_normal, c - a, normal),
            texture_uv_gradient(binding, uv_b - uv_a), texture_uv_gradient(binding, uv_c - uv_a));
}

float4 ray_surface_frame(RayHit hit, float3 normal, uint binding, bool use_supplied_tangent)
{
    const RayGeometryTriangle triangle = ray_triangles[hit.triangle];
    float3x3 local_to_world;
    if (!ray_surface_transform(hit, local_to_world)) { return float4(pbr_reference_tangent(normal), 1.0); }
    if (use_supplied_tangent && !texture_uses_second_uv(binding) && !texture_has_transform(binding))
    {
        const float4 a = ray_unpack_tangent(triangle.tangent_a);
        const float4 b = ray_unpack_tangent(triangle.tangent_b);
        const float4 c = ray_unpack_tangent(triangle.tangent_c);
        if (a.w != 0.0 && b.w != 0.0 && c.w != 0.0)
        {
            const float4 tangent = a + hit.barycentrics.x * (b - a) + hit.barycentrics.y * (c - a);
            return float4(pbr_project_tangent(normal, mul(tangent.xyz, local_to_world)),
                    (tangent.w < 0.0 ? -1.0 : 1.0) * float(ray_instances[hit.instance].orientation_sign));
        }
    }
    // UV1 and transformed normal maps derive their actual affine frame, matching raster.
    const bool second_uv = texture_uses_second_uv(binding);
    const float2 uv_a = second_uv ? triangle.uv1_a : triangle.uv0_a;
    const float2 uv_b = second_uv ? triangle.uv1_b : triangle.uv0_b;
    const float2 uv_c = second_uv ? triangle.uv1_c : triangle.uv0_c;
    const float2 ab = texture_uv_gradient(binding, uv_b - uv_a);
    const float2 ac = texture_uv_gradient(binding, uv_c - uv_a);
    const float uv_determinant = ab.x * ac.y - ab.y * ac.x;
    if (abs(uv_determinant) < 1e-20)
    {
        return float4(pbr_reference_tangent(normal), 1.0);
    }
    const float3 edge_ab = mul(triangle.b - triangle.a, local_to_world);
    const float3 edge_ac = mul(triangle.c - triangle.a, local_to_world);
    float3 tangent =(edge_ab * ac.y - edge_ac * ab.y) / uv_determinant;
    const float3 bitangent =(edge_ac * ab.x - edge_ab * ac.x) / uv_determinant;
    tangent = pbr_project_tangent(normal, tangent);
    const float3 cross_bitangent = cross(normal, tangent);
    const float sign = dot(cross_bitangent, bitangent) < 0.0 ? -1.0 : 1.0;
    return float4(tangent, sign);
}

float3 ray_surface_map(RayHit hit, float3 normal, uint binding, float scale, bool use_supplied_tangent)
{
    if (binding == 0u)
    {
        return normal;
    }
    const float4 frame = ray_surface_frame(hit, normal, binding, use_supplied_tangent);
    float3 mapped = decode_material_normal(binding, ray_surface_texture(binding, hit).xyz);
    mapped.xy *= scale;
    return ray_surface_normalize(
            frame.xyz * mapped.x + cross(normal, frame.xyz) *(frame.w * mapped.y) + normal * mapped.z, normal);
}

public float3 ray_base_emission(RayHit hit)
{
    const RayGpuMaterial source = ray_materials[hit.instance];
    return max(source.emission_cutoff.rgb * ray_surface_texture(source.emissive_sided.x, hit).rgb, 0.0);
}

public RaySurfaceMaterial ray_surface_material(RayHit hit, float3 view)
{
    const RayGpuMaterial source = ray_materials[hit.instance];
    RaySurfaceMaterial material;
    material.emission = ray_base_emission(hit);
    const float2 packed = ray_surface_texture(source.textures.y, hit).gb;
    const GpuAdvancedMaterial advanced = advanced_materials[hit.instance];
    const MaskedSurfaceSample overlay = sample_masked_surface(advanced, float4(hit.uv0, hit.uv1), true);
    const MaskedSurfaceSample overlay2 = sample_masked_surface2(advanced, float4(hit.uv0, hit.uv1), true);
    const float4 modifiers = sample_paint_modifiers(advanced, float4(hit.uv0, hit.uv1), true);
    const float3 color = modifiers.rgb * lerp(lerp(source.color_opacity.rgb * ray_surface_texture(source.textures.x, hit).rgb,
            overlay.color, overlay.weight), overlay2.color, overlay2.weight) * hit.vertex_color.rgb;
    const float2 base_factors = material_uses_specular_glossiness(advanced) ?
            float2(1.0 - saturate(advanced.anisotropy_glossiness.z * ray_surface_texture(advanced.maps.w, hit).a), 0.0) :
            saturate(source.material_factors.xy * packed);
    float2 factors = lerp(lerp(base_factors, overlay.roughness_metallic, overlay.weight), overlay2.roughness_metallic, overlay2.weight);
    factors.x = paint_roughness(factors.x, modifiers.a);
    material.geometric_normal = dot(hit.geometric_normal,
            view) >= 0.0 ? hit.geometric_normal : -hit.geometric_normal;
    const float3 surface_normal = ray_surface_bump(hit, ray_surface_normal(hit, material.geometric_normal), advanced);
    float3 normal = ray_surface_map(hit, surface_normal, source.textures.z,
            source.material_factors.z, true);
    if (advanced.masked_maps.x != 0u)
    {
        const float3 mapped = ray_surface_map(hit, surface_normal, advanced.masked_maps.w, advanced.masked_factors.y, true);
        normal = blend_masked_normal(normal, mapped, overlay.weight);
    }
    if (advanced.masked2_maps.x != 0u)
    {
        const float3 mapped = ray_surface_map(hit, surface_normal, advanced.masked2_maps.w, advanced.masked2_factors.y, true);
        normal = blend_masked_normal(normal, mapped, overlay2.weight);
    }
    if (dot(normal, view) <= 0.0 || dot(normal, material.geometric_normal) <= 0.0)
    {
        normal = material.geometric_normal;
    }
    float3 coat_normal = ray_surface_map(hit, surface_normal, source.layers.maps1.x,
            source.layers.coat.w, false);
    if (dot(coat_normal, view) <= 0.0 || dot(coat_normal, material.geometric_normal) <= 0.0)
    {
        coat_normal = material.geometric_normal;
    }
    const uint tangent_binding = material_uses_hair(source.layers) ? 0u : source.textures.z;
    material.pbr = evaluate_layers(source.layers, color, factors.x, factors.y, normal, coat_normal,
            float4(hit.uv0, hit.uv1), true, hit.instance, ray_surface_frame(hit, normal, tangent_binding, true));
    if (material.pbr.unlit)
    {
        material.emission = color + (material.pbr.unlit_add_emission ? material.emission : float3(0.0));
    }
    else if (material.pbr.coat > 0.0)
    {
        material.emission *= pbr_coat_transmittance(material.pbr.coat, dot(coat_normal, view));
    }
    return material;
}

public float ray_surface_bias(float3 position)
{
    return world_ray_bias(position);
}

public float3 ray_surface_direct(RayHit hit, RaySurfaceMaterial material, float3 view, float bias,
        uint coverage_seed = 0u, bool shadows = true)
{
    float3 result = 0.0;
    if (material.pbr.unlit)
    {
        return result;
    }
    LightIterator iterator = light_iterator(hit.position);
    uint index;
    [loop] while (next_light(iterator, index))
    {
        const AnalyticLight light = scene_lights[index];
        float3 direction = light.direction;
        float3 incident = light.radiance;
        float distance = 3.402823e38;
        if (light.kind != 0u && !local_light_incident(light, hit.position, direction, incident,
                        distance))
        {
            continue;
        }
        const float side = dot(material.geometric_normal, direction) > 0.0 ? 1.0 : -1.0;
        if (side < 0.0 && !material.pbr.hair && material.pbr.diffuse_transmission <= 0.0 &&
                !any(pbr_scatter_albedo(material.pbr, true) > 0.0))
        {
            continue;
        }
        const float3 response = pbr_evaluate(material.pbr, view, direction);
        if (!any(response > 0.0))
        {
            continue;
        }
        if (shadows && light.shadows != 0u)
        {
            const float3 shadow_origin =
            hit.position +(side * material.geometric_normal + direction) * bias;
            if (ray_shadowed(shadow_origin, direction, 0.0, max(0.0, distance - 2.0 * bias), coverage_seed ^ coverage_hash(index)))
            {
                continue;
            }
        }
        result += response * incident;
    }
    return result;
}

public float3 ray_surface_direct(RayHit hit, RaySurfaceMaterial material, float3 view)
{
    return ray_surface_direct(hit, material, view, ray_surface_bias(hit.position));
}
