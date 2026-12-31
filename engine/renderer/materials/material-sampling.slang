module material_sampling;

import frame.frame_data;


struct GpuTextureBinding
{
    uint texture;
    uint sampler;
    uint flags;
    uint filtering;
    float3 uv_row0;
    float3 uv_row1;
    uint product_extent;
};

StructuredBuffer<GpuTextureBinding> material_bindings : register(t144);

Texture2D<float4> material_texture_resource(GpuTextureBinding parameters)
{
    return ResourceDescriptorHeap[NonUniformResourceIndex(material_descriptor_base + parameters.texture)];
}

SamplerState material_sampler_resource(GpuTextureBinding parameters)
{
    return SamplerDescriptorHeap[NonUniformResourceIndex(material_sampler_base + parameters.sampler)];
}


public bool texture_uses_second_uv(uint binding)
{
    return binding != 0u && (material_bindings[binding].flags & 1u) != 0u;
}

public bool texture_has_transform(uint binding)
{
    return binding != 0u && (material_bindings[binding].flags & 4u) != 0u;
}

public float2 transform_texture_uv(uint binding, float2 uv)
{
    if (binding == 0u) { return uv; }
    const GpuTextureBinding parameters = material_bindings[binding];
    return float2(dot(parameters.uv_row0, float3(uv, 1.0)), dot(parameters.uv_row1, float3(uv, 1.0)));
}

public float2 texture_uv_gradient(uint binding, float2 gradient)
{
    if (binding == 0u) { return gradient; }
    const GpuTextureBinding parameters = material_bindings[binding];
    return float2(dot(parameters.uv_row0.xy, gradient), dot(parameters.uv_row1.xy, gradient));
}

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
    return texture_uses_second_uv(binding) ? uv.zw : uv.xy;
}

float4 material_sample_level(GpuTextureBinding parameters, float2 uv, uint level, bool nearest)
{
    Texture2D<float4> texture = material_texture_resource(parameters);
    // Resolve the texture before branching. A conditional GetDimensions
    // followed by SampleLevel loses the nonuniform descriptor flag in DXIL
    // on descriptor tables. Adjacent rays can hit different materials.
    uint width, height, levels;
    texture.GetDimensions(level, width, height, levels);
    if (nearest)
    {
        const float2 size = float2(width, height);
        // A linear sample at a texel center is an exact nearest fetch. Keeping
        // address handling in the original sampler preserves Repeat/Clamp/Mirror.
        uv = (floor(uv * size) + 0.5) / size;
    }
    return texture.SampleLevel(material_sampler_resource(parameters), uv, float(level));
}

float4 material_sample_filtered_impl(GpuTextureBinding parameters, float2 uv, float2 dx, float2 dy)
{
    Texture2D<float4> texture = material_texture_resource(parameters);
    uint width, height, levels;
    texture.GetDimensions(0u, width, height, levels);
    const uint2 product = uint2(parameters.product_extent & 0xffffu, parameters.product_extent >> 16u);
    // Each mip halves the longest axis with integer truncation. Its highest
    // set bit therefore drops by exactly one, even for odd extents.
    const uint base = firstbithigh(max(product.x, product.y)) - firstbithigh(max(width, height));
    const float2 size = float2(product);
    const float footprint_squared = max(dot(dx * size, dx * size), dot(dy * size, dy * size));
    const float lod = 0.5 * log2(max(footprint_squared, 1.0e-20));
    // SampleGrad may approximate oblique footprint lengths. Use the same
    // isotropic LOD for default trilinear filtering and authored filters.
    const float product_level = clamp(lod, float(base), float(base + max(levels, 1u) - 1u));
    const float level = product_level - float(base);
    if (parameters.filtering == 0u)
    {
        return texture.SampleLevel(material_sampler_resource(parameters), uv, level);
    }
    const bool nearest_mag = (parameters.filtering & 1u) != 0u;
    const bool nearest_min = (parameters.filtering & 2u) != 0u;
    const uint mip_filter = (parameters.filtering >> 2u) & 3u; // Linear, nearest, none.
    // Khronos texture magnification crossover for linear MAG and nearest MIN
    // with mipmaps. Other filter pairs switch at a one-texel footprint.
    const float crossover = !nearest_mag && nearest_min && mip_filter != 2u ? 0.5 : 0.0;
    if (lod <= crossover)
    {
        return material_sample_level(parameters, uv, 0u, nearest_mag);
    }
    if (mip_filter == 2u)
    {
        return material_sample_level(parameters, uv, 0u, nearest_min);
    }
    if (mip_filter == 1u)
    {
        return material_sample_level(parameters, uv, uint(floor(product_level + 0.5)) - base, nearest_min);
    }
    if (!nearest_min)
    {
        return texture.SampleLevel(material_sampler_resource(parameters), uv, level);
    }
    // Nearest texels in adjacent mips have different centers. Sampling twice
    // is necessary; snapping only at the base mip changes the requested filter.
    const uint low = uint(floor(level));
    const uint high = min(low + 1u, levels - 1u);
    return lerp(material_sample_level(parameters, uv, low, true),
            material_sample_level(parameters, uv, high, true), frac(level));
}

// Keep the explicit-gradient filtering implementation shared across material
// slots. SM 6.8 callable DXIL needs scalar arguments/results; an inline vector
// wrapper preserves convenient callers without a vector function-call ABI.
// Derivatives are evaluated by the caller, outside this callable helper.
[noinline]
void material_sample_filtered_shared(uint texture_index, uint sampler_index, uint filtering, uint product_extent,
        float u, float v, float dx_u, float dx_v, float dy_u, float dy_v,
        out float r, out float g, out float b, out float a)
{
    GpuTextureBinding parameters = {};
    parameters.texture = texture_index;
    parameters.sampler = sampler_index;
    parameters.filtering = filtering;
    parameters.product_extent = product_extent;
    const float4 result = material_sample_filtered_impl(parameters, float2(u, v), float2(dx_u, dx_v), float2(dy_u, dy_v));
    r = result.r;
    g = result.g;
    b = result.b;
    a = result.a;
}

float4 material_sample_filtered(GpuTextureBinding parameters, float2 uv, float2 dx, float2 dy)
{
    float r, g, b, a;
    material_sample_filtered_shared(parameters.texture, parameters.sampler, parameters.filtering, parameters.product_extent,
            uv.x, uv.y, dx.x, dx.y, dy.x, dy.y, r, g, b, a);
    return float4(r, g, b, a);
}

public float4 sample_material_texture_grad(uint binding, float2 uv, float2 dx, float2 dy)
{
    if (binding == 0u) { return 1.0; }
    const GpuTextureBinding parameters = material_bindings[binding];
    return material_sample_filtered(parameters, transform_texture_uv(binding, uv),
            texture_uv_gradient(binding, dx), texture_uv_gradient(binding, dy));
}

public float4 sample_material_texture(uint binding, float2 uv)
{
    return sample_material_texture_grad(binding, uv, ddx(uv), ddy(uv));
}

public float4 sample_material_texture_base_level(uint binding, float2 uv)
{
    if (binding == 0u)
    {
        return 1.0;
    }
    const GpuTextureBinding parameters = material_bindings[binding];
    // Base-level reads give raster cutouts and rays the same texture lookup.
    return material_sample_level(parameters, transform_texture_uv(binding, uv), 0u, (parameters.filtering & 1u) != 0u);
}

public float2 material_texture_texel_size(uint binding)
{
    uint width, height, levels;
    material_texture_resource(material_bindings[binding]).GetDimensions(0u, width, height, levels);
    return 1.0 / float2(max(width, 1u), max(height, 1u));
}

// Bump derivatives operate in the transformed image coordinates. Applying the
// transform here a second time would change their physical height and direction.
public float sample_material_height(uint binding, float2 transformed_uv)
{
    const GpuTextureBinding parameters = material_bindings[binding];
    return material_sample_level(parameters, transformed_uv, 0u, (parameters.filtering & 1u) != 0u).r;
}

public float sample_alpha(uint binding, float2 uv)
{
    if (binding == 0u)
        return 1.0;
    const GpuTextureBinding parameters = material_bindings[binding];
    const float2 mapped = transform_texture_uv(binding, uv);
    if ((parameters.filtering & 1u) != 0u)
        return material_sample_level(parameters, mapped, 0u, true).a;

    // Fixed-function interpolation can round a rejected alpha up to the cutoff.
    // Gather the addressed base-level taps at the cell midpoint so hardware
    // coordinate rounding cannot shift the cell. Keep the original weights.
    Texture2D<float4> texture = material_texture_resource(parameters);
    uint width, height, levels;
    texture.GetDimensions(0u, width, height, levels);
    const float2 size = float2(width, height);
    const float2 p = mapped * size - 0.5;
    const float2 f = frac(p);
    const float4 taps = texture.GatherAlpha(material_sampler_resource(parameters), (floor(p) + 1.0) / size);
    return lerp(lerp(taps.w, taps.z, f.x), lerp(taps.x, taps.y, f.x), f.y);
}

// Only primary evaluation in an opt-in kernel reads these bits.
public uint hemisphere_correction()
{
#ifdef TAJS_NORMAL_COMPARISON
    return (indirect_work.w >> 3u) & 3u;
#else
    return 0u;
#endif
}

public float3 decode_material_normal(uint binding, float3 texel, uint correction = 0u)
{
    float3 normal = texel * 2.0 - 1.0;
    // BC5 stores tangent-space XY; reconstruct the positive normal hemisphere.
    if (binding != 0u && (material_bindings[binding].flags & 2u) != 0u)
    {
        // Limit the filtered radius, preserving azimuth. Do not treat
        // either stored channel as a complete direction on its own.
        if ((correction & 1u) != 0u)
        {
            const float radius = 254.0 / 255.0;
            const float squared = dot(normal.xy, normal.xy);
            if (squared > radius * radius)
                normal.xy *= radius * rsqrt(squared);
        }
        normal.z = sqrt(saturate(1.0 - dot(normal.xy, normal.xy)));
    }
    return normal;
}
