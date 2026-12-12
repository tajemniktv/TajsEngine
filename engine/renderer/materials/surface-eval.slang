module surface_eval;

import frame.raster_surface;
import materials.material_sampling;
import materials.material_layers;
import materials.bump_map;
import materials.pbr;

public void require_coverage(Surface input, bool front_face)
{
    if (material_is_null_interface(surface_layers(input)))
    {
        discard;
    }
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

public struct SurfaceDerivatives
{
    public float3 world_x;
    public float3 world_y;
    public float3 normal_x;
    public float3 normal_y;
    public float4 uv_x;
    public float4 uv_y;
    public bool explicit_gradients;
};

SurfaceDerivatives raster_derivatives(Surface input)
{
    SurfaceDerivatives result;
    result.world_x = ddx(input.world);
    result.world_y = ddy(input.world);
    result.normal_x = ddx(input.normal);
    result.normal_y = ddy(input.normal);
    result.uv_x = ddx(input.uv);
    result.uv_y = ddy(input.uv);
    result.explicit_gradients = false;
    return result;
}

float4 surface_sample(uint binding, Surface input, SurfaceDerivatives derivatives)
{
    const float2 uv = texture_uv(binding, input.uv);
    return derivatives.explicit_gradients ? sample_material_texture_grad(binding, uv,
            texture_uv(binding, derivatives.uv_x), texture_uv(binding, derivatives.uv_y))
        : sample_material_texture(binding, uv);
}

public float3 material_vertex_normal(Surface input, bool front_face, SurfaceDerivatives derivatives)
{
    const bool front = input.orientation >= 0.0 ? front_face : !front_face;
    // Procedural primitives have a legacy winding and always use their authored outward normals.
    float3 normal = input.normal;
    float squared_length = dot(normal, normal);
    if (squared_length <= 1e-20 || !isfinite(squared_length))
    {
        normal = cross(derivatives.world_x, derivatives.world_y);
        squared_length = dot(normal, normal);
    }
    normal = squared_length > 1e-20 && isfinite(squared_length) ?
            normal * rsqrt(squared_length) : float3(0.0, 1.0, 0.0);
    return normal *(front || input.emissive_sided.y == 2u ? 1.0 : -1.0);
}

public float3 material_vertex_normal(Surface input, bool front_face)
{
    return material_vertex_normal(input, front_face, raster_derivatives(input));
}

float3 material_bumped_normal(Surface input, bool front_face, SurfaceDerivatives derivatives)
{
    const float3 normal = material_vertex_normal(input, front_face, derivatives);
    const GpuAdvancedMaterial advanced = advanced_materials[input.source_row];
    const uint binding = advanced.scatter_maps.w;
    // Height follows the authored surface, even when a two-sided material is
    // viewed from behind. Only the final shading normal changes its facing.
    const float orientation = dot(input.normal, normal) >= 0.0 ? 1.0 : -1.0;
    return material_bump_normal(binding, advanced.scatter_retroreflection.w * orientation,
            transform_texture_uv(binding, texture_uv(binding, input.uv)), normal,
            derivatives.world_x, derivatives.world_y,
            bump_normal_derivative(input.normal, derivatives.normal_x, normal),
            bump_normal_derivative(input.normal, derivatives.normal_y, normal),
            texture_uv_gradient(binding, texture_uv(binding, derivatives.uv_x)),
            texture_uv_gradient(binding, texture_uv(binding, derivatives.uv_y)));
}

public float3 material_geometric_normal(Surface input, bool front_face, SurfaceDerivatives derivatives)
{
    const float3 vertex = material_vertex_normal(input, front_face, derivatives);
    const float3 face = cross(derivatives.world_x, derivatives.world_y);
    const float squared_length = dot(face, face);
    if (squared_length <= 1e-20 || !isfinite(squared_length))
    {
        return vertex;
    }
    // Screen derivatives recover the triangle plane, including for smooth meshes.
    // Its orientation still follows the material's authored/two-sided convention.
    return face * ((dot(face, vertex) >= 0.0 ? 1.0 : -1.0) * rsqrt(squared_length));
}

public float3 material_geometric_normal(Surface input, bool front_face)
{
    return material_geometric_normal(input, front_face, raster_derivatives(input));
}

public float4 material_tangent_frame(Surface input, float3 normal, uint binding,
        bool use_supplied_tangent, SurfaceDerivatives derivatives)
{
    float3 tangent = input.tangent.xyz;
    float handedness = input.tangent.w;
    if (!use_supplied_tangent || handedness == 0.0 || texture_uses_second_uv(binding) || texture_has_transform(binding))
    {
        const float3 dpdx = derivatives.world_x;
        const float3 dpdy = derivatives.world_y;
        const float2 duvdx = texture_uv_gradient(binding, texture_uv(binding, derivatives.uv_x));
        const float2 duvdy = texture_uv_gradient(binding, texture_uv(binding, derivatives.uv_y));
        const float determinant = duvdx.x * duvdy.y - duvdx.y * duvdy.x;
        if (abs(determinant) < 1e-20)
        {
            return float4(pbr_reference_tangent(normal), 1.0);
        }
        tangent =(dpdx * duvdy.y - dpdy * duvdx.y) / determinant;
        const float3 bitangent =(dpdy * duvdx.x - dpdx * duvdy.x) / determinant;
        handedness = dot(cross(normal, tangent), bitangent) < 0.0 ? -1.0 : 1.0;
    }
    return float4(pbr_project_tangent(normal, tangent), handedness < 0.0 ? -1.0 : 1.0);
}

float3 mapped_normal(Surface input, float3 normal, uint binding, float scale,
        bool use_supplied_tangent, SurfaceDerivatives derivatives)
{
    if (binding == 0u)
    {
        return normal;
    }
    const float4 frame = material_tangent_frame(input, normal, binding, use_supplied_tangent, derivatives);
    const float3 tangent = frame.xyz;
    const float3 bitangent = cross(normal, tangent) * frame.w;
    float3 map = decode_material_normal(binding, surface_sample(binding, input, derivatives).xyz);
    map.xy *= scale;
    const float3 mapped = tangent * map.x + bitangent * map.y + normal * map.z;
    const float mapped_length = dot(mapped, mapped);
    return mapped_length > 1e-12 ? mapped * rsqrt(mapped_length) : normal;
}

float3 mapped_normal(Surface input, float3 normal, uint binding, float scale, bool use_supplied_tangent)
{
    return mapped_normal(input, normal, binding, scale, use_supplied_tangent, raster_derivatives(input));
}

float3 layered_normal(Surface input, float3 vertex_normal, GpuAdvancedMaterial advanced, float weight, float weight2, SurfaceDerivatives derivatives)
{
    const float3 base = mapped_normal(input, vertex_normal, input.textures.z, input.material_factors.z, true, derivatives);
    float3 result = base;
    if (advanced.masked_maps.x != 0u)
        result = blend_masked_normal(result, mapped_normal(input, vertex_normal, advanced.masked_maps.w, advanced.masked_factors.y, true, derivatives), weight);
    if (advanced.masked2_maps.x != 0u)
        result = blend_masked_normal(result, mapped_normal(input, vertex_normal, advanced.masked2_maps.w, advanced.masked2_factors.y, true, derivatives), weight2);
    return result;
}

public float3 shading_normal(Surface input, bool front_face, SurfaceDerivatives derivatives)
{
    const GpuAdvancedMaterial advanced = advanced_materials[input.source_row];
    const MaskedSurfaceSample overlay = sample_masked_surface(advanced, input.uv, false, derivatives.uv_x,
            derivatives.uv_y, derivatives.explicit_gradients);
    const MaskedSurfaceSample overlay2 = sample_masked_surface2(advanced, input.uv, false, derivatives.uv_x,
            derivatives.uv_y, derivatives.explicit_gradients);
    return layered_normal(input, material_bumped_normal(input, front_face, derivatives), advanced, overlay.weight, overlay2.weight, derivatives);
}

public float3 material_coat_normal(Surface input, bool front_face, SurfaceDerivatives derivatives)
{
    return mapped_normal(input, material_bumped_normal(input, front_face, derivatives), input.maps1.x,
            input.coat.w, false, derivatives);
}

public float3 shading_normal(Surface input, bool front_face)
{
    return shading_normal(input, front_face, raster_derivatives(input));
}

float2 base_roughness_metallic(Surface input, SurfaceDerivatives derivatives, GpuAdvancedMaterial advanced)
{
    if (material_uses_specular_glossiness(advanced))
    {
        return float2(1.0 - saturate(advanced.anisotropy_glossiness.z * surface_sample(advanced.maps.w, input, derivatives).a), 0.0);
    }
    const float4 packed = surface_sample(input.textures.y, input, derivatives);
    return saturate(input.material_factors.xy * packed.gb);
}

public float2 roughness_metallic(Surface input, SurfaceDerivatives derivatives)
{
    if (material_uses_hair(surface_layers(input)))
    {
        return float2(1.0, 0.0);
    }
    const GpuAdvancedMaterial advanced = advanced_materials[input.source_row];
    const MaskedSurfaceSample overlay = sample_masked_surface(advanced, input.uv, false, derivatives.uv_x,
            derivatives.uv_y, derivatives.explicit_gradients);
    const MaskedSurfaceSample overlay2 = sample_masked_surface2(advanced, input.uv, false, derivatives.uv_x,
            derivatives.uv_y, derivatives.explicit_gradients);
    float2 factors = lerp(lerp(base_roughness_metallic(input, derivatives, advanced), overlay.roughness_metallic, overlay.weight), overlay2.roughness_metallic, overlay2.weight);
    factors.x = paint_roughness(factors.x, sample_paint_modifiers(advanced, input.uv, false, derivatives.uv_x, derivatives.uv_y, derivatives.explicit_gradients).a);
    return factors;
}

public float2 roughness_metallic(Surface input)
{
    return roughness_metallic(input, raster_derivatives(input));
}

public EvaluatedMaterial evaluate_material(Surface input, bool front_face, SurfaceDerivatives derivatives)
{
    EvaluatedMaterial material;
    const GpuAdvancedMaterial advanced = advanced_materials[input.source_row];
    const MaskedSurfaceSample overlay = sample_masked_surface(advanced, input.uv, false, derivatives.uv_x,
            derivatives.uv_y, derivatives.explicit_gradients);
    const MaskedSurfaceSample overlay2 = sample_masked_surface2(advanced, input.uv, false, derivatives.uv_x,
            derivatives.uv_y, derivatives.explicit_gradients);
    material.base_color = lerp(input.color_opacity.rgb * surface_sample(input.textures.x, input, derivatives).rgb,
            overlay.color * input.vertex_color.rgb, overlay.weight);
    const float4 modifiers = sample_paint_modifiers(advanced, input.uv, false, derivatives.uv_x, derivatives.uv_y, derivatives.explicit_gradients);
    material.base_color = lerp(material.base_color, overlay2.color * input.vertex_color.rgb, overlay2.weight) * modifiers.rgb;
    const float2 parameters = lerp(lerp(base_roughness_metallic(input, derivatives, advanced), overlay.roughness_metallic, overlay.weight), overlay2.roughness_metallic, overlay2.weight);
    material.roughness = paint_roughness(parameters.x, modifiers.a);
    material.metallic = parameters.y;
    material.ao = lerp(1.0, surface_sample(input.textures.w, input, derivatives).r, input.material_factors.w);
    material.emission = input.emission_cutoff.xyz * surface_sample(input.emissive_sided.x, input, derivatives).rgb;
    const float3 vertex_normal = material_bumped_normal(input, front_face, derivatives);
    material.normal = layered_normal(input, vertex_normal, advanced, overlay.weight, overlay2.weight, derivatives);
    const float3 coat_normal = mapped_normal(input, vertex_normal, input.maps1.x, input.coat.w, false, derivatives);
    const GpuMaterialLayers layers = surface_layers(input);
    const uint tangent_binding = material_uses_hair(layers) ? 0u : input.textures.z;
    const float4 tangent = material_tangent_frame(input, material.normal, tangent_binding, true, derivatives);
    material.pbr = evaluate_layers(layers, material.base_color, material.roughness,
            material.metallic,
            material.normal, coat_normal, input.uv, false, input.source_row, tangent, false,
            derivatives.uv_x, derivatives.uv_y, derivatives.explicit_gradients);
    if (material.pbr.hair)
    {
        material.roughness = material.pbr.roughness;
        material.metallic = material.pbr.metallic;
    }
    return material;
}

public EvaluatedMaterial evaluate_material(Surface input, bool front_face)
{
    return evaluate_material(input, front_face, raster_derivatives(input));
}
