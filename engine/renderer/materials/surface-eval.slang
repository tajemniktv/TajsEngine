module surface_eval;

import frame.raster_surface;
import materials.material_sampling;
import materials.material_layers;
import materials.pbr;

public void require_coverage(Surface input, bool front_face)
{
    const bool front = input.orientation >= 0.0 ? front_face : !front_face;
    if (!front && input.emissive_sided.y == 0u)
    {
        discard;
    }
    const float cutoff = input.emission_cutoff.w;
    if (cutoff > 0.0 &&
            sample_alpha(input.textures.x, texture_uv(input.textures.x,
                            input.uv)) * input.color_opacity.w < cutoff)
    {
        discard;
    }
}

public struct EvaluatedMaterial
{
    public float3 base_color;
    public float roughness;
    public float metallic;
    public float ao;
    public float3 emission;
    public float3 normal;
    public PbrSurface pbr;
};

public float3 material_vertex_normal(Surface input, bool front_face)
{
    const bool front = input.orientation >= 0.0 ? front_face : !front_face;
    // Procedural primitives have a legacy winding and always use their authored outward normals.
    float3 normal = input.normal;
    float squared_length = dot(normal, normal);
    if (squared_length <= 1e-20 || !isfinite(squared_length))
    {
        normal = cross(ddx(input.world), ddy(input.world));
        squared_length = dot(normal, normal);
    }
    normal = squared_length > 1e-20 && isfinite(squared_length) ?
            normal * rsqrt(squared_length) : float3(0.0, 1.0, 0.0);
    return normal *(front || input.emissive_sided.y == 2u ? 1.0 : -1.0);
}

public float3 material_geometric_normal(Surface input, bool front_face)
{
    const float3 vertex = material_vertex_normal(input, front_face);
    const float3 face = cross(ddx(input.world), ddy(input.world));
    const float squared_length = dot(face, face);
    if (squared_length <= 1e-20 || !isfinite(squared_length))
    {
        return vertex;
    }
    // Screen derivatives recover the triangle plane, including for smooth meshes.
    // Its orientation still follows the material's authored/two-sided convention.
    return face * ((dot(face, vertex) >= 0.0 ? 1.0 : -1.0) * rsqrt(squared_length));
}

float3 mapped_normal(Surface input, float3 normal, uint binding, float scale,
        bool use_supplied_tangent)
{
    if (binding == 0u)
    {
        return normal;
    }

    const float2 uv = texture_uv(binding, input.uv);
    float3 tangent = input.tangent.xyz;
    float handedness = input.tangent.w;
    if (!use_supplied_tangent || handedness == 0.0 ||(binding & 65536u) != 0u)
    {
        const float3 dpdx = ddx(input.world);
        const float3 dpdy = ddy(input.world);
        const float2 duvdx = ddx(uv);
        const float2 duvdy = ddy(uv);
        const float determinant = duvdx.x * duvdy.y - duvdx.y * duvdy.x;
        if (abs(determinant) < 1e-20)
        {
            return normal;
        }
        tangent =(dpdx * duvdy.y - dpdy * duvdx.y) / determinant;
        const float3 bitangent =(dpdy * duvdx.x - dpdx * duvdy.x) / determinant;
        handedness = dot(cross(normal, tangent), bitangent) < 0.0 ? -1.0 : 1.0;
    }
    tangent -= normal * dot(normal, tangent);
    const float length_squared = dot(tangent, tangent);
    if (length_squared < 1e-12)
    {
        return normal;
    }
    tangent *= rsqrt(length_squared);
    const float3 bitangent = cross(normal, tangent) * handedness;
    float3 map = decode_material_normal(binding, sample_material_texture(binding, uv).xyz);
    map.xy *= scale;
    const float3 mapped = tangent * map.x + bitangent * map.y + normal * map.z;
    const float mapped_length = dot(mapped, mapped);
    return mapped_length > 1e-12 ? mapped * rsqrt(mapped_length) : normal;
}

public float3 shading_normal(Surface input, bool front_face)
{
    return mapped_normal(input, material_vertex_normal(input, front_face), input.textures.z,
            input.material_factors.z, true);
}

public float2 roughness_metallic(Surface input)
{
    const float4 packed = sample_material_texture(input.textures.y, texture_uv(input.textures.y,
                    input.uv));
    return saturate(input.material_factors.xy * packed.gb);
}

public EvaluatedMaterial evaluate_material(Surface input, bool front_face)
{
    EvaluatedMaterial material;
    material.base_color = input.color_opacity.rgb *
        sample_material_texture(input.textures.x, texture_uv(input.textures.x, input.uv)).rgb;
    const float2 parameters = roughness_metallic(input);
    material.roughness = parameters.x;
    material.metallic = parameters.y;
    material.ao = lerp(1.0, sample_material_texture(input.textures.w, texture_uv(input.textures.w,
                            input.uv)).r,
            input.material_factors.w);
    material.emission = input.emission_cutoff.xyz *
        sample_material_texture(input.emissive_sided.x, texture_uv(input.emissive_sided.x,
                    input.uv)).rgb;
    material.normal = shading_normal(input, front_face);
    const float3 coat_normal = mapped_normal(input, material_vertex_normal(input, front_face),
            input.maps1.x, input.coat.w, false);
    material.pbr = evaluate_layers(surface_layers(input), material.base_color, material.roughness,
            material.metallic,
            material.normal, coat_normal, input.uv, false);
    return material;
}
