module material_sampling;

#ifdef TAJS_EXTENDED_MATERIAL_BINDINGS
Texture2D<float4> material_textures[] : register(t0, space1);
#else
Texture2D<float4> material_textures[96] : register(t0, space1);
#endif
SamplerState material_samplers[9] : register(s1);

public uint coverage_hash(uint value)
{
    value ^= value >> 16u;
    value *= 0x7feb352du;
    value ^= value >> 15u;
    value *= 0x846ca68bu;
    return value ^ (value >> 16u);
}

public float coverage_sample(uint key)
{
    return float(coverage_hash(key) >> 8u) * (1.0 / 16777216.0);
}

public float2 texture_uv(uint binding, float4 uv)
{
    return(binding & 65536u) == 0 ? uv.xy : uv.zw;
}

public float4 sample_material_texture(uint binding, float2 uv)
{
    const uint texture = binding & 65535u;
    if (texture == 0)
    {
        return 1.0;
    }
    const uint sampler =(binding >> 17u) & 15u;
    return material_textures[NonUniformResourceIndex(texture)].Sample(
            material_samplers[NonUniformResourceIndex(sampler)], uv);
}

public float4 sample_material_texture_base_level(uint binding, float2 uv)
{
    const uint texture = binding & 65535u;
    if (texture == 0)
    {
        return 1.0;
    }
    const uint sampler =(binding >> 17u) & 15u;
    // Base-level reads give raster cutouts and rays the same texture lookup.
    return material_textures[NonUniformResourceIndex(texture)].SampleLevel(
            material_samplers[NonUniformResourceIndex(sampler)], uv, 0);
}

public float sample_alpha(uint binding, float2 uv)
{
    return sample_material_texture_base_level(binding, uv).a;
}

public float3 decode_material_normal(uint binding, float3 texel)
{
    float3 normal = texel * 2.0 - 1.0;
    // Bit 21 denotes an effective BC5 view. Its two channels store tangent-space XY.
    if ((binding &(1u << 21u)) != 0u)
    {
        normal.z = sqrt(saturate(1.0 - dot(normal.xy, normal.xy)));
    }
    return normal;
}
