// The two kernels share a root signature. The first uses the CPU material
// prototype, the second addresses current and previous immutable placements.
ByteAddressBuffer source : register(t0);
ByteAddressBuffer prior : register(t1);
RWByteAddressBuffer output_rows : register(u0);
RWByteAddressBuffer output_bounds : register(u1);

cbuffer Parameters : register(b0)
{
    uint count;
    uint stride;
    uint head_low;
    uint head_high;
    uint seed;
    uint casts_shadows;
    float fraction;
    float rate;
    float radius;
    float width;
    float wind_x;
    float wind_z;
    float scatter;
    float rise;
    float gravity;
    uint geometry_offset;
    float3 box_min;
    int previous_shift;
    float3 box_max;
    uint previous_count;
};

uint scramble(uint x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    return x ^ (x >> 16);
}

float sample_dimension(uint key, uint dimension)
{
    return float(scramble(key + dimension * 0x9e3779b9u) >> 8u) * (1.0 / 16777216.0);
}

[numthreads(64, 1, 1)]
void GenerateParticleInstances(uint3 thread : SV_DispatchThreadID)
{
    uint row = thread.x;
    if (row >= count) return;
    uint ordinal_low = head_low - row;
    uint ordinal_high = head_high - uint(head_low < row);
    uint key = scramble(ordinal_low) ^ scramble(ordinal_high) ^ scramble(seed);
    float t = (float(row) + fraction) / rate;
    float size = radius * (0.65 + 0.35 * sample_dimension(key, 0u));
    float3 local = float3((sample_dimension(key, 1u) - 0.5) * width + t * (wind_x + (sample_dimension(key, 2u) - 0.5) * scatter),
                          t * (rise - 0.5 * gravity * t),
                          (sample_dimension(key, 3u) - 0.5) * width + t * (wind_z + (sample_dimension(key, 4u) - 0.5) * scatter));
    uint dst = row * stride;
    float3 origin = asfloat(source.Load3(72u));
    float3 lower = 0.0, upper = 0.0;
    [unroll]
    for (uint i = 0; i < 3u; ++i)
    {
        float3 axis = asfloat(source.Load3(i * 12u));
        origin += local[i] * axis;
        axis *= size;
        output_rows.Store3(dst + i * 12u, asuint(axis));
        output_rows.Store3(dst + 36u + i * 12u, asuint(asfloat(source.Load3(36u + i * 12u)) / size));
        float3 a = axis * box_min[i];
        float3 b = axis * box_max[i];
        lower += min(a, b);
        upper += max(a, b);
    }
    output_rows.Store3(dst + 72u, asuint(origin));
    output_rows.Store(dst + 84u, row | (source.Load(84u) & 0x80000000u));
    for (uint offset = 88u; offset < stride; offset += 4u)
        output_rows.Store(dst + offset, source.Load(offset));
    uint bounds = row * 32u;
    output_bounds.Store3(bounds, asuint(origin + lower));
    output_bounds.Store3(bounds + 12u, asuint(origin + upper));
    output_bounds.Store2(bounds + 24u, uint2(casts_shadows, 0u));
}

[numthreads(64, 1, 1)]
void ParticleSurfaceHistory(uint3 thread : SV_DispatchThreadID)
{
    uint row = thread.x;
    if (row >= count) return;
    int old_row = int(row) + previous_shift;
    bool match = old_row >= 0 && uint(old_row) < previous_count;
    uint dst = row * 84u;
    [unroll]
    for (uint i = 0; i < 4u; ++i)
    {
        uint offset = i == 3u ? 72u : i * 12u;
        uint3 values;
        if (match) values = prior.Load3(uint(old_row) * stride + offset);
        else values = source.Load3(row * stride + offset);
        output_rows.Store4(dst + i * 16u, uint4(values, asuint(i == 3u ? 1.0 : 0.0)));
    }
    // Here the low/high words carry the stable owner, not the spawn ordinal.
    output_rows.Store4(dst + 64u, uint4(head_low, head_high, uint(match), geometry_offset));
    output_rows.Store(dst + 80u, 0xffffffffu);
}
