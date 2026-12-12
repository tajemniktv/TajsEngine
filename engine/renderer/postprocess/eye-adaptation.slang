// The resolved lighting buffer is unexposed linear Rec.709 in cd/m².
// Each 8x8 group meters a 16x16 tile. Keep the fractional log luminance
// inside each bin so a slowly changing uniform field has no visible steps.
Texture2D<float4> radiance : register(t0);
RWStructuredBuffer<uint2> meter : register(u0);
cbuffer MeterParameters : register(b0)
{
    uint2 sample_grid;
    uint reset_history;
    float elapsed_s;
    float light_half_life_s;
    float dark_half_life_s;
};

static const uint bin_count = 64;
static const float log_min = -20.0;
static const float bin_width = 40.0 / float(bin_count);
groupshared uint2 histogram[bin_count];

[numthreads(8, 8, 1)]
void MeterLuminance(uint3 group : SV_GroupID, uint3 local : SV_GroupThreadID, uint lane : SV_GroupIndex)
{
    histogram[lane] = uint2(0, 0);
    GroupMemoryBarrierWithGroupSync();
    uint2 size;
    radiance.GetDimensions(size.x, size.y);
    for (uint i = 0; i < 4; ++i)
    {
        const uint2 sample_xy = group.xy * 16 + local.xy + 8 * uint2(i & 1, i >> 1);
        if (all(sample_xy < sample_grid))
        {
            const float2 uv = (float2(sample_xy) + 0.5) / float2(sample_grid);
            const uint2 pixel = min(uint2(uv * float2(size)), size - 1);
            const float3 rgb = max(radiance.Load(int3(pixel, 0)).rgb, 0.0);
            const float y = dot(rgb, float3(0.2126, 0.7152, 0.0722));
            const float position = clamp((log2(max(y, exp2(log_min))) - log_min) / bin_width, 0.0, float(bin_count) - 0.001);
            const uint bin = uint(position);
            const float2 offset = uv * 2.0 - 1.0;
            const uint weight = uint(round(64.0 * exp2(-2.0 * dot(offset, offset))));
            InterlockedAdd(histogram[bin].x, weight);
            InterlockedAdd(histogram[bin].y, weight * uint(round(frac(position) * 255.0)));
        }
    }
    GroupMemoryBarrierWithGroupSync();
    const uint tile = group.y * ((sample_grid.x + 15) / 16) + group.x;
    // Element zero is the previous adaptation state, retained across frames.
    meter[1 + tile * bin_count + lane] = histogram[lane];
}

[numthreads(64, 1, 1)]
void AdaptLuminance(uint lane : SV_GroupIndex)
{
    const uint2 groups = (sample_grid + 15) / 16;
    uint2 sum = 0;
    for (uint tile = 0; tile < groups.x * groups.y; ++tile)
    {
        sum += meter[1 + tile * bin_count + lane];
    }
    histogram[lane] = sum;
    GroupMemoryBarrierWithGroupSync();
    if (lane != 0)
    {
        return;
    }

    // Ignore the darkest 5% and brightest 10% by weight, including partial
    // boundary bins. Small lamps and the solar disc should not drive exposure.
    float total = 0;
    for (uint i = 0; i < bin_count; ++i)
    {
        total += float(histogram[i].x);
    }
    const float lower = 0.05 * total;
    const float upper = 0.90 * total;
    float seen = 0;
    float integral = 0;
    for (uint i = 0; i < bin_count; ++i)
    {
        const float count = float(histogram[i].x);
        const float retained = max(0.0, min(seen + count, upper) - max(seen, lower));
        const float fraction = float(histogram[i].y) / max(255.0 * count, 1.0);
        integral += retained * (log_min + (float(i) + fraction) * bin_width);
        seen += count;
    }
    const float target = integral / max(upper - lower, 1.0);
    float adapted = target;
    if (reset_history == 0)
    {
        const float previous = asfloat(meter[0].y);
        const float night = 1.0 - smoothstep(log2(0.003), log2(0.3), previous);
        const float half_life = target < previous ? dark_half_life_s * (1.0 + 4.0 * night) : light_half_life_s;
        adapted = lerp(target, previous, exp2(-elapsed_s / max(0.01, half_life)));
    }

    // Anchor middle gray at 30 cd/m². Preserve one fifth of the scene's
    // brightness range and a further fifth below 0.1 cd/m².
    const float gray = log2(0.18) + 0.20 * (adapted - log2(30.0)) + 0.20 * min(0.0, adapted - log2(0.1));
    meter[0] = asuint(float2(exp2(gray - adapted), adapted));
}
