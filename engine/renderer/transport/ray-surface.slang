module ray_surface;

import frame.frame_data;
import emitters.lights;
import materials.material_sampling;
import materials.material_layers;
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

float3 ray_surface_normal(RayHit hit, float3 geometric)
{
    const RayGeometryTriangle triangle = ray_triangles[hit.triangle];
    const float3x3 world_to_local =(float3x3) ray_instances[hit.instance].world_to_local;
    const float3 a = ray_unpack_normal(triangle.normal_a, 0.0);
    const float3 b = ray_unpack_normal(triangle.normal_b, 0.0);
    const float3 c = ray_unpack_normal(triangle.normal_c, 0.0);
    const float3 local_normal = a + hit.barycentrics.x *(b - a) + hit.barycentrics.y *(c - a);
    const float3 normal = ray_surface_normalize(mul(world_to_local, local_normal), geometric);
    return dot(normal, geometric) >= 0.0 ? normal : -normal;
}

float3 ray_surface_map(RayHit hit, float3 normal, uint binding, float scale)
{
    if ((binding & 65535u) == 0u)
    {
        return normal;
    }
    const RayGeometryTriangle triangle = ray_triangles[hit.triangle];
    const float3x3 world_to_local =(float3x3) ray_instances[hit.instance].world_to_local;
    const bool second_uv =(binding & 65536u) != 0u;
    const float2 uv_a = second_uv ? triangle.uv1_a : triangle.uv0_a;
    const float2 uv_b = second_uv ? triangle.uv1_b : triangle.uv0_b;
    const float2 uv_c = second_uv ? triangle.uv1_c : triangle.uv0_c;
    const float2 ab = uv_b - uv_a;
    const float2 ac = uv_c - uv_a;
    const float uv_determinant = ab.x * ac.y - ab.y * ac.x;
    if (abs(uv_determinant) < 1e-12)
    {
        return normal;
    }

    // Reconstruct the tangent frame from the selected UV set and the actual affine triangle.
    const float3 cofactor_x = cross(world_to_local[1], world_to_local[2]);
    const float3 cofactor_y = cross(world_to_local[2], world_to_local[0]);
    const float3 cofactor_z = cross(world_to_local[0], world_to_local[1]);
    const float determinant = dot(world_to_local[0], cofactor_x);
    if (determinant == 0.0 || !isfinite(determinant))
    {
        return normal;
    }
    const float3x3 local_to_world = transpose(float3x3(cofactor_x, cofactor_y,
                    cofactor_z)) / determinant;
    const float3 edge_ab = mul(triangle.b - triangle.a, local_to_world);
    const float3 edge_ac = mul(triangle.c - triangle.a, local_to_world);
    float3 tangent =(edge_ab * ac.y - edge_ac * ab.y) / uv_determinant;
    const float3 bitangent =(edge_ac * ab.x - edge_ab * ac.x) / uv_determinant;
    tangent -= normal * dot(normal, tangent);
    tangent = ray_surface_normalize(tangent, 0.0);
    if (dot(tangent, tangent) == 0.0)
    {
        return normal;
    }
    const float3 cross_bitangent = cross(normal, tangent);
    const float sign = dot(cross_bitangent, bitangent) < 0.0 ? -1.0 : 1.0;
    float3 mapped = decode_material_normal(binding, ray_surface_texture(binding, hit).xyz);
    mapped.xy *= scale;
    return ray_surface_normalize(
            tangent * mapped.x + cross_bitangent *(sign * mapped.y) + normal * mapped.z, normal);
}

public RaySurfaceMaterial ray_surface_material(RayHit hit, float3 view)
{
    const RayGpuMaterial source = ray_materials[hit.instance];
    RaySurfaceMaterial material;
    const float3 color = saturate(source.color_opacity.rgb * ray_surface_texture(source.textures.x,
                    hit).rgb);
    material.emission = max(source.emission_cutoff.rgb * ray_surface_texture(
                    source.emissive_sided.x, hit).rgb, 0.0);
    const float2 packed = ray_surface_texture(source.textures.y, hit).gb;
    const float2 factors = saturate(source.material_factors.xy * packed);
    material.geometric_normal = dot(hit.geometric_normal,
            view) >= 0.0 ? hit.geometric_normal : -hit.geometric_normal;
    const float3 surface_normal = ray_surface_normal(hit, material.geometric_normal);
    float3 normal = ray_surface_map(hit, surface_normal, source.textures.z,
            source.material_factors.z);
    if (dot(normal, view) <= 0.0 || dot(normal, material.geometric_normal) <= 0.0)
    {
        normal = material.geometric_normal;
    }
    float3 coat_normal = ray_surface_map(hit, surface_normal, source.layers.maps1.x,
            source.layers.coat.w);
    if (dot(coat_normal, view) <= 0.0 || dot(coat_normal, material.geometric_normal) <= 0.0)
    {
        coat_normal = material.geometric_normal;
    }
    material.pbr = evaluate_layers(source.layers, color, factors.x, factors.y, normal, coat_normal,
            float4(hit.uv0, hit.uv1), true);
    if (material.pbr.unlit)
    {
        material.emission = color;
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

public float3 ray_surface_direct(RayHit hit, RaySurfaceMaterial material, float3 view, float bias, uint coverage_seed = 0u)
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
        if (side < 0.0 && material.pbr.diffuse_transmission <= 0.0)
        {
            continue;
        }
        const float3 response = pbr_evaluate(material.pbr, view, direction);
        if (!any(response > 0.0))
        {
            continue;
        }
        if (light.shadows != 0u)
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
