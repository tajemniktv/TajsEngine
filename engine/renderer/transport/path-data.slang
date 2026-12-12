module path_data;

import frame.frame_data;

public StructuredBuffer<uint4> transport_words : register(t1);

public uint2 boundary_fields(uint instance, bool inside)
{
    if ((path_options.z & 0xc0000000u) == 0u)
    {
        return uint2(0u);
    }
    const uint4 fields = transport_words[1u + instance];
    const uint density = inside ? fields.x : fields.y;
    const uint curve = (path_options.z & 0x40000000u) != 0u ? (inside ? fields.z : fields.w) : 0u;
    return uint2(density, curve);
}

public float3 spectral_transmittance(uint curve, float distance)
{
    if (!(distance > 0.0))
    {
        return 1.0;
    }
    // Beer attenuation precedes D65 integration. Each record stores the
    // signed CIE-to-linear-sRGB contribution and sigma_a for one wavelength.
    float3 transmission = 0.0;
    [loop] for (uint i = 0u; i < 471u; ++i)
    {
        const float4 sample = asfloat(transport_words[curve + i]);
        transmission += sample.xyz * exp(-sample.w * distance);
    }
    return saturate(transmission);
}

// Integrate rho ds and, if a sampled optical distance is reached, invert
// that integral in the crossing cell. Direction is unit length in WORLD
// space only, so scaling a volume changes its optical thickness correctly.
public float2 density_segment(uint field, float3 origin, float3 direction, float maximum, float target)
{
    if (field == 0u)
    {
        return float2(maximum, min(maximum, target));
    }
    const uint4 grid = transport_words[field];
    const float4 x = asfloat(transport_words[field + 1u]);
    const float4 y = asfloat(transport_words[field + 2u]);
    const float4 z = asfloat(transport_words[field + 3u]);
    const float4 p = float4(origin, 1.0);
    const float3 start = float3(dot(x, p), dot(y, p), dot(z, p)) * float3(grid.xyz);
    const float3 delta = float3(dot(x.xyz, direction), dot(y.xyz, direction), dot(z.xyz, direction)) * float3(grid.xyz);
    const bool3 parallel = delta == 0.0;
    if (any(parallel & ((start < 0.0) | (start >= float3(grid.xyz)))))
    {
        return float2(0.0, maximum);
    }
    const float infinity = 3.402823466e38;
    const float3 safe = select(parallel, 1.0, delta);
    const float3 t0 = -start / safe;
    const float3 t1 = (float3(grid.xyz) - start) / safe;
    const float3 near_t = select(parallel, -infinity, min(t0, t1));
    const float3 far_t = select(parallel, infinity, max(t0, t1));
    float time = max(0.0, max(near_t.x, max(near_t.y, near_t.z)));
    const float end = min(maximum, min(far_t.x, min(far_t.y, far_t.z)));
    if (!(time < end))
    {
        return float2(0.0, maximum);
    }

    int3 cell = clamp(int3(floor(start + delta * time)), int3(0), int3(grid.xyz) - 1);
    const int3 stride = int3(sign(delta));
    float integral = 0.0;
    // At most nx + ny + nz planes can be crossed, including a zero-length
    // first interval when starting on a plane and travelling backward.
    [loop] for (uint i = 0; i <= 192u; ++i)
    {
        const float3 face = float3(cell + max(stride, int3(0)));
        const float3 crossing = select(parallel, infinity, (face - start) / safe);
        const float next = min(end, max(time, min(crossing.x, min(crossing.y, crossing.z))));
        const uint index = uint(cell.x) + grid.x * (uint(cell.y) + grid.y * uint(cell.z));
        const float rho = asfloat(transport_words[grid.w + (index >> 2u)][index & 3u]);
        const float accumulated = min(infinity, integral + rho * (next - time));
        if (target < accumulated)
        {
            return float2(accumulated, time + (target - integral) / rho);
        }
        integral = accumulated;
        if (next >= end)
        {
            break;
        }
        cell += select(crossing <= next, stride, int3(0));
        if (any(cell < 0) || any(cell >= int3(grid.xyz)))
        {
            break;
        }
        time = next;
    }
    return float2(integral, maximum);
}
