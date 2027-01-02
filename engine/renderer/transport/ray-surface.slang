module ray_surface;

import frame.frame_data;
import emitters.direct_sampling;
import materials.material_sampling;
import materials.material_layers;
import geometry.scene_instance;
import materials.bump_map;
import materials.pbr;
import transport.ray_query;

public struct RaySurfaceMaterial
{
    public float3 emission;
    public float ao;
    public float3 geometric_normal;
    public PbrSurface pbr;
};

public float3 ray_surface_normalize(float3 vector, float3 fallback)
{
    const float length_squared = dot(vector, vector);
    return isfinite(length_squared) && length_squared > 1e-20 ? vector * rsqrt(
            length_squared) : fallback;
}

LayerCoordinates hit_coordinates(RayHit hit)
{
    return material_coordinates(float4(hit.uv0, hit.uv1), true);
}

float3 ray_surface_vertex_normal(uint packed, float3x3 world_to_local)
{
    // Match instance_surface: transform and normalize each vertex before
    // interpolation. Normalizing only the final sum changes a smooth normal
    // field under nonuniform instance scale. Missing normals stay zero so the
    // final interpolated normal can retain its geometric fallback.
    return ray_surface_normalize(mul(world_to_local, ray_unpack_normal(packed, 0.0)), 0.0);
}

public float3 ray_surface_source_normal(RayHit hit)
{
    const RayGeometryTriangle triangle = ray_triangle(hit);
    const float3x3 world_to_local =(float3x3) ray_instances[hit.ray_slot].world_to_local;
    const float3 a = ray_surface_vertex_normal(triangle.normal_a, world_to_local);
    const float3 b = ray_surface_vertex_normal(triangle.normal_b, world_to_local);
    const float3 c = ray_surface_vertex_normal(triangle.normal_c, world_to_local);
    return a + hit.barycentrics.x * (b - a) + hit.barycentrics.y * (c - a);
}

float3 ray_surface_normal(RayHit hit, float3 geometric)
{
    const float3 normal = ray_surface_normalize(ray_surface_source_normal(hit), geometric);
    return dot(normal, geometric) >= 0.0 ? normal : -normal;
}

public bool ray_surface_transform(RayHit hit, out float3x3 local_to_world)
{
    const float3x3 world_to_local =(float3x3) ray_instances[hit.ray_slot].world_to_local;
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
    const RayGeometryTriangle triangle = ray_triangle(hit);
    const float3x3 world_to_local = (float3x3) ray_instances[hit.ray_slot].world_to_local;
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

public float4 ray_surface_source_tangent(RayHit hit, RayGeometryTriangle triangle, float3x3 local_to_world)
{
    const float4 a = ray_unpack_tangent(triangle.tangent_a);
    const float4 b = ray_unpack_tangent(triangle.tangent_b);
    const float4 c = ray_unpack_tangent(triangle.tangent_c);
    const float4 tangent = a + hit.barycentrics.x * (b - a) + hit.barycentrics.y * (c - a);
    return float4(mul(tangent.xyz, local_to_world), tangent.w * float(ray_instances[hit.ray_slot].orientation_sign));
}

float4 ray_surface_frame(RayHit hit, float3 normal, uint binding, bool use_supplied_tangent)
{
    const RayGeometryTriangle triangle = ray_triangle(hit);
    float3x3 local_to_world;
    if (!ray_surface_transform(hit, local_to_world)) { return float4(pbr_reference_tangent(normal), 1.0); }
    if (use_supplied_tangent && material_accepts_tangent(binding, scene_instances[hit.surface_row].material.layers))
    {
        const float4 tangent = ray_surface_source_tangent(hit, triangle, local_to_world);
        if (tangent.w != 0.0)
        {
            return material_supplied_frame(normal, tangent);
        }
    }
    const float4 uv_a = float4(triangle.uv0_a, triangle.uv1_a);
    return material_uv_frame(normal, binding,
            mul(triangle.b - triangle.a, local_to_world), mul(triangle.c - triangle.a, local_to_world),
            float4(triangle.uv0_b, triangle.uv1_b) - uv_a, float4(triangle.uv0_c, triangle.uv1_c) - uv_a);
}

float3 ray_surface_map(RayHit hit, float3 normal, uint binding, float scale, bool use_supplied_tangent, uint correction)
{
    if (binding == 0u)
    {
        return normal;
    }
    const float4 frame = ray_surface_frame(hit, normal, binding, use_supplied_tangent);
    return material_normal_map(normal, frame, binding, scale, hit_coordinates(hit), correction);
}

public float3 ray_base_emission(RayHit hit)
{
    const GpuSurfaceMaterial source = scene_instances[hit.surface_row].material;
    return material_base_emission(source.emission_cutoff.rgb, source.emissive_sided.x, hit_coordinates(hit));
}

public RaySurfaceMaterial ray_surface_material(RayHit hit, float3 view, bool omit_detail_normal = false,
        bool include_emission = true, uint correction = 0u)
{
    const GpuSurfaceMaterial source = scene_instances[hit.surface_row].material;
    RaySurfaceMaterial material;
    const LayerCoordinates coordinates = hit_coordinates(hit);
    const GpuAdvancedMaterial advanced = advanced_materials[hit.surface_row];
    const SurfacePaint paint = sample_surface_paint(advanced, coordinates);
    const float3 color = material_color(paint, source.color_opacity.rgb * hit.vertex_color.rgb,
            hit.vertex_color.rgb, source.textures.x, coordinates);
    const float2 factors = material_roughness_metallic(paint, advanced, source.material_factors.xy, source.textures.y, coordinates);
    material.geometric_normal = dot(hit.geometric_normal,
            view) >= 0.0 ? hit.geometric_normal : -hit.geometric_normal;
    const float3 surface_normal = ray_surface_bump(hit, ray_surface_normal(hit, material.geometric_normal), advanced);
    float3 base_normal = surface_normal;
    [branch] if (!omit_detail_normal)
    {
        base_normal = ray_surface_map(hit, surface_normal, source.textures.z, source.material_factors.z, true, correction);
    }
    float3 lower = surface_normal;
    float3 upper = surface_normal;
    if (advanced.masked_maps.x != 0u)
    {
        lower = ray_surface_map(hit, surface_normal, advanced.masked_maps.w, advanced.masked_factors.y, true, correction);
    }
    if (advanced.masked2_maps.x != 0u)
    {
        upper = ray_surface_map(hit, surface_normal, advanced.masked2_maps.w, advanced.masked2_factors.y, true, correction);
    }
    const float3 normal = pbr_shading_normal(painted_normal(paint, base_normal, lower, upper), material.geometric_normal, view, correction);
    const float3 coat_normal = pbr_shading_normal(ray_surface_map(hit, surface_normal, source.layers.maps1.x,
            source.layers.coat.w, false, correction), material.geometric_normal, view, correction);
    const uint tangent_binding = material_uses_hair(source.layers) ? 0u : source.textures.z;
    material.pbr = evaluate_layers(source.layers, color, factors.x, factors.y, normal, coat_normal,
            coordinates, hit.surface_row, ray_surface_frame(hit, normal, tangent_binding, true));
    material.ao = material_occlusion(source.material_factors.w, source.textures.w, coordinates);
    material.emission = pbr_emission(material.pbr, include_emission ? ray_base_emission(hit) : float3(0.0), view);
    return material;
}

public float3 ray_surface_direct(RayHit hit, RaySurfaceMaterial material, float3 view, float bias,
        uint coverage_seed = 0u, bool shadows = true)
{
    float3 result = 0.0;
    if (material.pbr.unlit)
    {
        return result;
    }
    // Only secondary receivers use this evaluator. The camera lobe
    // selected the connection, not the response at its other endpoint.
    const SurfaceLobes enabled = {true, true, true};
    DirectLightSampler samples = direct_light_sampler(hit.position);
    AnalyticLightSample candidate;
    [loop] while (next_direct_light(samples, candidate))
    {
        const float3 direction = candidate.direction;
        float3 diffuse;
        const float3 response = pbr_composable_direct(material.pbr, material.geometric_normal, view, direction, enabled, diffuse);
        if (!any(response > 0.0))
        {
            continue;
        }
        if (shadows && candidate.light.shadows != 0u)
        {
            const float3 shadow_origin = shadow_ray_origin(hit.position, material.geometric_normal, direction, bias);
            if (ray_shadowed(shadow_origin, direction, 0.0, shadow_ray_maximum(candidate.distance, bias),
                    coverage_seed ^ coverage_hash(candidate.row)))
            {
                continue;
            }
        }
        result += response * candidate.incident;
    }
    return result;
}
