module ray_surface;

import frame.frame_data;
import emitters.lights;
import materials.material_sampling;
import materials.pbr;
import transport.ray_query;

public struct RaySurfaceMaterial {
    public float3 base_color;
    public float3 emission;
    public float3 geometric_normal;
    public float3 normal;
    public float roughness;
    public float metallic;
};

public float3 ray_surface_normalize(float3 vector, float3 fallback) {
    const float length_squared = dot(vector, vector);
    return isfinite(length_squared) && length_squared > 1e-20 ? vector * rsqrt(length_squared) : fallback;
}

float4 ray_surface_texture(uint binding, RayHit hit) {
    const float2 uv = texture_uv(binding, float4(hit.uv0, hit.uv1));
    return sample_material_texture_base_level(binding, uv);
}

float3 unpack_normal(uint code, float3 fallback) {
    if (code == 0x80008000u) {
        return fallback;
    }
    const float2 oct = float2(int(code << 16u) >> 16, int(code) >> 16) / 32767.0;
    float3 normal = float3(oct, 1.0 - abs(oct.x) - abs(oct.y));
    const float2 signs = float2(normal.x >= 0.0 ? 1.0 : -1.0, normal.y >= 0.0 ? 1.0 : -1.0);
    normal.xy -= max(0.0, -normal.z) * signs;
    return normalize(normal);
}

float3 ray_surface_shading_normal(RayHit hit, float3 geometric, RayGpuMaterial material) {
    const RayGeometryTriangle triangle = ray_triangles[hit.triangle];
    const float3x3 world_to_local = (float3x3)ray_instances[hit.instance].world_to_local;
    const float3 a = unpack_normal(triangle.normal_a, 0.0);
    const float3 b = unpack_normal(triangle.normal_b, 0.0);
    const float3 c = unpack_normal(triangle.normal_c, 0.0);
    const float3 local_normal = a + hit.barycentrics.x * (b - a) + hit.barycentrics.y * (c - a);
    float3 normal = ray_surface_normalize(mul(world_to_local, local_normal), geometric);
    if (dot(normal, geometric) < 0.0) {
        normal = -normal;
    }

    const uint binding = material.textures.z;
    if ((binding & 65535u) == 0u) {
        return normal;
    }
    const bool second_uv = (binding & 65536u) != 0u;
    const float2 uv_a = second_uv ? triangle.uv1_a : triangle.uv0_a;
    const float2 uv_b = second_uv ? triangle.uv1_b : triangle.uv0_b;
    const float2 uv_c = second_uv ? triangle.uv1_c : triangle.uv0_c;
    const float2 ab = uv_b - uv_a;
    const float2 ac = uv_c - uv_a;
    const float uv_determinant = ab.x * ac.y - ab.y * ac.x;
    if (abs(uv_determinant) < 1e-12) {
        return normal;
    }

    // Reconstruct the tangent frame from the selected UV set and the actual affine triangle.
    const float3 cofactor_x = cross(world_to_local[1], world_to_local[2]);
    const float3 cofactor_y = cross(world_to_local[2], world_to_local[0]);
    const float3 cofactor_z = cross(world_to_local[0], world_to_local[1]);
    const float determinant = dot(world_to_local[0], cofactor_x);
    if (determinant == 0.0 || !isfinite(determinant)) {
        return normal;
    }
    const float3x3 local_to_world = transpose(float3x3(cofactor_x, cofactor_y, cofactor_z)) / determinant;
    const float3 edge_ab = mul(triangle.b - triangle.a, local_to_world);
    const float3 edge_ac = mul(triangle.c - triangle.a, local_to_world);
    float3 tangent = (edge_ab * ac.y - edge_ac * ab.y) / uv_determinant;
    const float3 bitangent = (edge_ac * ab.x - edge_ab * ac.x) / uv_determinant;
    tangent -= normal * dot(normal, tangent);
    tangent = ray_surface_normalize(tangent, 0.0);
    if (dot(tangent, tangent) == 0.0) {
        return normal;
    }
    const float3 cross_bitangent = cross(normal, tangent);
    const float sign = dot(cross_bitangent, bitangent) < 0.0 ? -1.0 : 1.0;
    float3 mapped = 2.0 * ray_surface_texture(binding, hit).xyz - 1.0;
    mapped.xy *= material.material_factors.z;
    return ray_surface_normalize(tangent * mapped.x + cross_bitangent * (sign * mapped.y) + normal * mapped.z, normal);
}

public RaySurfaceMaterial ray_surface_material(RayHit hit, float3 view) {
    const RayGpuMaterial source = ray_materials[hit.instance];
    RaySurfaceMaterial material;
    material.base_color = saturate(source.color_opacity.rgb * ray_surface_texture(source.textures.x, hit).rgb);
    material.emission = max(source.emission_cutoff.rgb * ray_surface_texture(source.emissive_sided.x, hit).rgb, 0.0);
    const float2 packed = ray_surface_texture(source.textures.y, hit).gb;
    material.roughness = clamp(source.material_factors.x * packed.x, pbr_min_roughness, 1.0);
    material.metallic = saturate(source.material_factors.y * packed.y);
    material.geometric_normal = dot(hit.geometric_normal, view) >= 0.0 ? hit.geometric_normal : -hit.geometric_normal;
    material.normal = ray_surface_shading_normal(hit, material.geometric_normal, source);
    if (dot(material.normal, view) <= 0.0 || dot(material.normal, material.geometric_normal) <= 0.0) {
        material.normal = material.geometric_normal;
    }
    return material;
}

public float ray_surface_bias(float3 position) {
    return world_ray_bias(position);
}

public float3 ray_surface_direct(RayHit hit, RaySurfaceMaterial material, float3 view, float bias) {
    float3 result = 0.0;
    uint light_count, stride;
    scene_lights.GetDimensions(light_count, stride);
    [loop] for (uint index = 0u; index < light_count; ++index) {
        const AnalyticLight light = scene_lights[index];
        float3 direction = light.direction;
        float3 incident = light.radiance;
        float distance = 3.402823e38;
        if (light.kind != 0u && !local_light_incident(light, hit.position, direction, incident, distance)) {
            continue;
        }
        if (dot(material.geometric_normal, direction) <= 0.0 || dot(material.normal, direction) <= 0.0) {
            continue;
        }
        if (light.shadows != 0u) {
            const float3 shadow_origin = hit.position + (material.geometric_normal + direction) * bias;
            if (ray_occluded(shadow_origin, direction, 0.0, max(0.0, distance - 2.0 * bias), true)) {
                continue;
            }
        }
        result += pbr_direct_light(material.base_color, material.roughness, material.metallic,
                                   material.normal, view, direction) * incident;
    }
    return result;
}

public float3 ray_surface_direct(RayHit hit, RaySurfaceMaterial material, float3 view) {
    return ray_surface_direct(hit, material, view, ray_surface_bias(hit.position));
}
