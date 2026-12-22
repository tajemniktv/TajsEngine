module material_layers;

import materials.material_sampling;
import materials.pbr;

public struct GpuMaterialLayers
{
    public float4 dielectric;
    public float4 coat;
    public float4 sheen;
    public float4 transmission;
    public float4 attenuation;
    public float4 diffuse_transmission;
    public uint4 maps0;
    public uint4 maps1;
    public uint4 maps2;
};

public struct GpuAdvancedMaterial
{
    public float4 iridescence;
    public float4 anisotropy_glossiness;
    public uint4 maps;
    public float4 scatter_retroreflection; // Scatter, phase g, retroreflection, bump height in metres.
    public float4 multiscatter_color;
    public uint4 scatter_maps; // Strength A, color RGB, retroreflection R, height R.
    public float4 medium_inside_absorption;
    public float4 medium_inside_scattering;
    public float4 medium_outside_absorption;
    public float4 medium_outside_scattering;
    public float4 masked_color_roughness;
    public float4 masked_factors;
    public uint4 masked_maps;
    public float4 masked2_color_roughness;
    public float4 masked2_factors;
    public uint4 masked2_maps;
    public uint4 modifier_metallic_maps;
    public float4 hair_absorption_beta_m;
    public float4 hair_beta_n_alpha;
};

// Source SceneInstance rows are shared by raster, visibility reconstruction,
// primary guides, and ray materials even when draw/TLAS leaves are reordered.
public StructuredBuffer<GpuAdvancedMaterial> advanced_materials : register(t146);

public bool material_uses_specular_glossiness(GpuAdvancedMaterial advanced)
{
    return (uint(advanced.anisotropy_glossiness.w) & 1u) != 0u;
}

// The final scalar is an exact float-encoded bitset, shared with gpu_instance.
// Keep coverage separate from the BSDF and the existing sidedness encoding.
public bool material_is_unlit(GpuMaterialLayers layers)
{
    return (uint(layers.diffuse_transmission.w) & 1u) != 0u;
}

public bool material_is_blended(GpuMaterialLayers layers)
{
    return (uint(layers.diffuse_transmission.w) & 2u) != 0u;
}

public bool material_uses_hair(GpuMaterialLayers layers)
{
    return (uint(layers.diffuse_transmission.w) & 128u) != 0u;
}

public bool material_is_null_interface(GpuMaterialLayers layers)
{
    return (uint(layers.diffuse_transmission.w) & 16u) != 0u;
}

public bool material_has_explicit_boundary(GpuMaterialLayers layers)
{
    return (uint(layers.diffuse_transmission.w) & (16u | 32u | 64u)) != 0u;
}

public struct LayerCoordinates
{
    public float4 uv;
    public float4 dx;
    public float4 dy;
    public bool trace;
    public bool explicit_gradients;
};

public LayerCoordinates material_coordinates(float4 uv, bool trace, float4 dx = 0.0, float4 dy = 0.0, bool explicit_gradients = false)
{
    const LayerCoordinates coordinates = {uv, dx, dy, trace, explicit_gradients};
    return coordinates;
}

float4 layer_sample(uint binding, LayerCoordinates coordinates)
{
    const float2 uv = texture_uv(binding, coordinates.uv);
    if (coordinates.trace)
    {
        return sample_material_texture_base_level(binding, uv);
    }
    return coordinates.explicit_gradients ? sample_material_texture_grad(binding, uv,
            texture_uv(binding, coordinates.dx), texture_uv(binding, coordinates.dy)) : sample_material_texture(binding, uv);
}

public struct MaskedSurfaceSample
{
    public float weight;
    public float3 color;
    public float2 roughness_metallic;
};

float2 sample_roughness_metallic(uint binding, uint metallic_binding, LayerCoordinates coordinates)
{
    float2 signals = layer_sample(binding, coordinates).gb;
    if (metallic_binding != 0u)
    {
        signals.y = layer_sample(metallic_binding, coordinates).b;
    }
    return signals;
}

MaskedSurfaceSample sample_masked_surface(float4 color_roughness, float metallic, uint4 maps,
        uint metallic_binding, LayerCoordinates coordinates)
{
    MaskedSurfaceSample result = {};
    if (maps.x != 0u)
    {
        result.weight = saturate(layer_sample(maps.x, coordinates).r);
        result.color = color_roughness.rgb * layer_sample(maps.y, coordinates).rgb;
        result.roughness_metallic = saturate(float2(color_roughness.w, metallic) *
                sample_roughness_metallic(maps.z, metallic_binding, coordinates));
    }
    return result;
}

// Substrate paint is ordered bottom to top. Opacity, optical boundaries,
// emission and coat remain properties of the underlying material.
public struct SurfacePaint
{
    public MaskedSurfaceSample lower;
    public MaskedSurfaceSample upper;
    public float4 modifiers;
};

public SurfacePaint sample_surface_paint(GpuAdvancedMaterial material, LayerCoordinates coordinates)
{
    SurfacePaint paint;
    paint.lower = sample_masked_surface(material.masked_color_roughness, material.masked_factors.x, material.masked_maps,
            material.modifier_metallic_maps.z, coordinates);
    paint.upper = sample_masked_surface(material.masked2_color_roughness, material.masked2_factors.x, material.masked2_maps,
            material.modifier_metallic_maps.w, coordinates);
    paint.modifiers = material.modifier_metallic_maps.x == 0u ? float4(1.0, 1.0, 1.0, 128.0 / 255.0) :
            layer_sample(material.modifier_metallic_maps.x, coordinates);
    return paint;
}

// Raster interpolation already includes vertex modulation. Ray and guide
// adapters supply the same product. Paint layers still need the vertex tint.
public float3 material_color(SurfacePaint paint, float3 modulated, float3 vertex_color, uint binding, LayerCoordinates coordinates)
{
    const float3 modulated_base = modulated * layer_sample(binding, coordinates).rgb;
    const float3 lower = lerp(modulated_base, paint.lower.color * vertex_color, paint.lower.weight);
    return lerp(lower, paint.upper.color * vertex_color, paint.upper.weight) * paint.modifiers.rgb;
}

public float2 material_roughness_metallic(SurfacePaint paint, GpuAdvancedMaterial advanced,
        float2 factors, uint binding, LayerCoordinates coordinates)
{
    float2 base;
    if (material_uses_specular_glossiness(advanced))
    {
        base = float2(1.0 - saturate(advanced.anisotropy_glossiness.z * layer_sample(advanced.maps.w, coordinates).a), 0.0);
    }
    else
    {
        base = saturate(factors * sample_roughness_metallic(binding, advanced.modifier_metallic_maps.y, coordinates));
    }
    const float2 lower = lerp(base, paint.lower.roughness_metallic, paint.lower.weight);
    const float2 mixed = lerp(lower, paint.upper.roughness_metallic, paint.upper.weight);
    return float2(saturate(mixed.x + (paint.modifiers.a * 255.0 - 128.0) / 127.0), mixed.y);
}

public float material_occlusion(float strength, uint binding, LayerCoordinates coordinates)
{
    return lerp(1.0, layer_sample(binding, coordinates).r, strength);
}

public float3 material_base_emission(float3 emission, uint binding, LayerCoordinates coordinates)
{
    return max(0.0, emission * layer_sample(binding, coordinates).rgb);
}

// Raster derivatives and ray triangle edges are two bases for the same
// surface differential. Resolve the authored UV frame in either basis.
public bool material_accepts_tangent(uint binding, GpuMaterialLayers layers)
{
    // An untextured anisotropic lobe still uses the mesh's authored frame.
    const bool tangent_uv1 = (uint(layers.diffuse_transmission.w) & 256u) != 0u;
    return binding == 0u || (texture_uses_second_uv(binding) == tangent_uv1 && !texture_has_transform(binding));
}

public float4 material_supplied_frame(float3 normal, float4 tangent)
{
    return float4(pbr_project_tangent(normal, tangent.xyz), tangent.w < 0.0 ? -1.0 : 1.0);
}

public float4 material_uv_frame(float3 normal, uint binding, float3 dpdx, float3 dpdy, float4 uv_x, float4 uv_y)
{
    const float2 duvdx = texture_uv_gradient(binding, texture_uv(binding, uv_x));
    const float2 duvdy = texture_uv_gradient(binding, texture_uv(binding, uv_y));
    const float determinant = duvdx.x * duvdy.y - duvdx.y * duvdy.x;
    if (abs(determinant) < 1e-20)
    {
        return float4(pbr_reference_tangent(normal), 1.0);
    }
    const float3 tangent = pbr_project_tangent(normal, (dpdx * duvdy.y - dpdy * duvdx.y) / determinant);
    const float3 bitangent = (dpdy * duvdx.x - dpdx * duvdy.x) / determinant;
    return float4(tangent, dot(cross(normal, tangent), bitangent) < 0.0 ? -1.0 : 1.0);
}

public float3 material_normal_map(float3 normal, float4 frame, uint binding, float scale, LayerCoordinates coordinates)
{
    float3 map = decode_material_normal(binding, layer_sample(binding, coordinates).xyz);
    map.xy *= scale;
    const float3 bitangent = cross(normal, frame.xyz) * frame.w;
    const float3 mapped = frame.xyz * map.x + bitangent * map.y + normal * map.z;
    const float magnitude = dot(mapped, mapped);
    return isfinite(magnitude) && magnitude > 1e-12 ? mapped * rsqrt(magnitude) : normal;
}

float3 blend_masked_normal(float3 base_normal, float3 overlay_normal, float weight)
{
    const float3 mixed = lerp(base_normal, overlay_normal, weight);
    const float length_squared = dot(mixed, mixed);
    return length_squared > 1e-12 ? mixed * rsqrt(length_squared) : base_normal;
}

public float3 painted_normal(SurfacePaint paint, float3 base, float3 lower, float3 upper)
{
    if (paint.lower.weight > 0.0) base = blend_masked_normal(base, lower, paint.lower.weight);
    if (paint.upper.weight > 0.0) base = blend_masked_normal(base, upper, paint.upper.weight);
    return base;
}

public void evaluate_medium_interface(inout PbrSurface result, GpuMaterialLayers layers, GpuAdvancedMaterial advanced)
{
    result.null_interface = material_is_null_interface(layers);
    result.medium_interface = (uint(layers.diffuse_transmission.w) & 32u) != 0u;
    result.medium_inside_absorption = advanced.medium_inside_absorption.rgb;
    result.medium_inside_scattering = advanced.medium_inside_scattering.rgb;
    result.medium_inside_anisotropy = advanced.medium_inside_absorption.w;
    result.medium_outside_absorption = advanced.medium_outside_absorption.rgb;
    result.medium_outside_scattering = advanced.medium_outside_scattering.rgb;
    result.medium_outside_anisotropy = advanced.medium_outside_absorption.w;
}

public PbrSurface evaluate_layers(GpuMaterialLayers layers, float3 base_color, float roughness,
        float metallic,
        float3 normal, float3 coat_normal, LayerCoordinates coordinates, uint source_row, float4 tangent,
        bool tangent_resolved = false)
{
    const GpuAdvancedMaterial advanced = advanced_materials[source_row];
    PbrSurface result = {};
    result.base_color = base_color;
    result.roughness = roughness;
    result.metallic = metallic;
    result.normal = normal;
    result.coat_normal = coat_normal;
    result.ior = layers.dielectric.w;
    result.tangent = pbr_project_tangent(normal, tangent.xyz);
    result.hair = material_uses_hair(layers);
    if (result.hair)
    {
        // The shared roughness guide excludes fibers from substrate reflections.
        // Fiber indirect lighting is evaluated with its own four lobes.
        result.roughness = 1.0;
        result.metallic = 0.0;
        result.fiber.absorption = advanced.hair_absorption_beta_m.rgb;
        result.fiber.beta_m = advanced.hair_absorption_beta_m.w;
        result.fiber.beta_n = advanced.hair_beta_n_alpha.x;
        result.fiber.alpha_degrees = advanced.hair_beta_n_alpha.y;
        return result;
    }
    result.specular_factor = saturate(layers.coat.x * layer_sample(layers.maps0.x, coordinates).a);
    result.specular_color = layers.dielectric.rgb * layer_sample(layers.maps0.y, coordinates).rgb;
    result.coat = saturate(layers.coat.y * layer_sample(layers.maps0.z, coordinates).r);
    result.coat_roughness = saturate(layers.coat.z * layer_sample(layers.maps0.w, coordinates).g);
    result.sheen_color = layers.sheen.rgb * layer_sample(layers.maps1.y, coordinates).rgb;
    result.sheen_roughness = saturate(layers.sheen.w * layer_sample(layers.maps1.z, coordinates).a);
    result.transmission = saturate(layers.transmission.x * layer_sample(layers.maps1.w, coordinates).r);
    // Khronos volume thickness is a raster approximation. A traced ray uses the actual
    // path length inside the mesh. The positive factor still identifies a closed boundary.
    // The fourth map word stores the instance's geometric-mean scale for the raster slab.
    result.thickness_m = coordinates.trace ? layers.transmission.y
    : layers.transmission.y * layer_sample(layers.maps2.x, coordinates).g * asfloat(layers.maps2.w);
    result.attenuation_distance_m = layers.transmission.z;
    result.dispersion = layers.transmission.w;
    result.attenuation_color = layers.attenuation.rgb;
    result.diffuse_transmission = saturate(layers.attenuation.w * layer_sample(layers.maps2.y, coordinates).a);
    result.diffuse_transmission_color = layers.diffuse_transmission.rgb * layer_sample(
            layers.maps2.z, coordinates).rgb;
    result.unlit = material_is_unlit(layers);
    result.unlit_add_emission = (uint(layers.diffuse_transmission.w) & 4u) != 0u;
    result.specular_glossiness = material_uses_specular_glossiness(advanced);
    if (result.specular_glossiness)
    {
        result.specular_color = layers.dielectric.rgb * layer_sample(advanced.maps.w, coordinates).rgb;
        result.metallic = 0.0;
    }
    result.iridescence = saturate(advanced.iridescence.x * layer_sample(advanced.maps.x, coordinates).r);
    result.iridescence_ior = advanced.iridescence.y;
    result.iridescence_thickness_nm = lerp(advanced.iridescence.z, advanced.iridescence.w,
            layer_sample(advanced.maps.y, coordinates).g);
    result.retroreflection = saturate(advanced.scatter_retroreflection.z * layer_sample(advanced.scatter_maps.z, coordinates).r);
    result.scatter = saturate(advanced.scatter_retroreflection.x * layer_sample(advanced.scatter_maps.x, coordinates).a);
    result.scatter_anisotropy = advanced.scatter_retroreflection.y;
    result.multiscatter_color = saturate(advanced.multiscatter_color.rgb * layer_sample(advanced.scatter_maps.y, coordinates).rgb);
    result.scatter_volume = layers.transmission.y > 0.0;
    result.interface_ior = advanced.medium_inside_scattering.w;
    result.interface_thin = (uint(layers.diffuse_transmission.w) & 8u) != 0u;
    evaluate_medium_interface(result, layers, advanced);
    if (result.interface_ior > 0.0)
    {
        result.ior = result.interface_ior;
    }
    // A missing anisotropy image is +T with full strength, not a white RGB texel.
    const float3 anisotropy_map = advanced.maps.z != 0u ? layer_sample(advanced.maps.z, coordinates).rgb : float3(1.0, 0.5, 1.0);
    result.anisotropy = saturate(advanced.anisotropy_glossiness.x * anisotropy_map.b);
    if (!tangent_resolved && result.anisotropy > 0.0)
    {
        float2 direction = anisotropy_map.rg * 2.0 - 1.0;
        const float length_squared = dot(direction, direction);
        direction = length_squared > 1.0e-20 ? direction * rsqrt(length_squared) : float2(1.0, 0.0);
        const float rotation = advanced.anisotropy_glossiness.y;
        const float2 rotated = float2(cos(rotation) * direction.x - sin(rotation) * direction.y,
                sin(rotation) * direction.x + cos(rotation) * direction.y);
        result.tangent = normalize(result.tangent * rotated.x + cross(normal, result.tangent) *
                ((tangent.w < 0.0 ? -1.0 : 1.0) * rotated.y));
    }
    return result;
}
