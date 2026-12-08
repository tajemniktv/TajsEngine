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

float4 layer_sample(uint binding, float4 uv, bool trace)
{
    const float2 coordinates = texture_uv(binding, uv);
    return trace ? sample_material_texture_base_level(binding, coordinates)
    : sample_material_texture(binding, coordinates);
}

public PbrSurface evaluate_layers(GpuMaterialLayers layers, float3 base_color, float roughness,
        float metallic,
        float3 normal, float3 coat_normal, float4 uv, bool trace)
{
    PbrSurface result;
    result.base_color = base_color;
    result.roughness = roughness;
    result.metallic = metallic;
    result.normal = normal;
    result.coat_normal = coat_normal;
    result.ior = layers.dielectric.w;
    result.specular_factor = saturate(layers.coat.x * layer_sample(layers.maps0.x, uv, trace).a);
    result.specular_color = layers.dielectric.rgb * layer_sample(layers.maps0.y, uv, trace).rgb;
    result.coat = saturate(layers.coat.y * layer_sample(layers.maps0.z, uv, trace).r);
    result.coat_roughness = saturate(layers.coat.z * layer_sample(layers.maps0.w, uv, trace).g);
    result.sheen_color = layers.sheen.rgb * layer_sample(layers.maps1.y, uv, trace).rgb;
    result.sheen_roughness = saturate(layers.sheen.w * layer_sample(layers.maps1.z, uv, trace).a);
    result.transmission = saturate(layers.transmission.x * layer_sample(layers.maps1.w, uv,
                    trace).r);
    // Khronos volume thickness is a raster approximation. A traced ray uses the actual
    // path length inside the mesh. The positive factor still identifies a closed boundary.
    // The fourth map word stores the instance's geometric-mean scale for the raster slab.
    result.thickness_m = trace ? layers.transmission.y
    : layers.transmission.y * layer_sample(layers.maps2.x, uv, false).g * asfloat(layers.maps2.w);
    result.attenuation_distance_m = layers.transmission.z;
    result.dispersion = layers.transmission.w;
    result.attenuation_color = layers.attenuation.rgb;
    result.diffuse_transmission = saturate(layers.attenuation.w * layer_sample(layers.maps2.y, uv,
                    trace).a);
    result.diffuse_transmission_color = layers.diffuse_transmission.rgb * layer_sample(
            layers.maps2.z, uv, trace).rgb;
    result.unlit = material_is_unlit(layers);
    return result;
}
