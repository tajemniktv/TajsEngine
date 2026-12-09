module ray_counters;

#ifndef TAJS_RAY_DIAGNOSTICS
#define TAJS_RAY_DIAGNOSTICS 0
#endif

// This binding exists only in explicitly compiled diagnostic variants. Normal
// shaders inline empty helpers and do not contain atomics or a UAV dependency.
#if TAJS_RAY_DIAGNOSTICS
RWByteAddressBuffer software_ray_counters : register(u0, space3);
#endif

public void ray_counter_add(uint index, uint amount = 1u)
{
#if TAJS_RAY_DIAGNOSTICS
    uint previous;
    software_ray_counters.InterlockedAdd(index * 4u, amount, previous);
    if (previous > 0xffffffffu - amount)
    {
        uint ignored;
        software_ray_counters.InterlockedOr(15u * 4u, 1u, ignored);
    }
#endif
}

public void ray_counter_max(uint index, uint value)
{
#if TAJS_RAY_DIAGNOSTICS
    uint ignored;
    software_ray_counters.InterlockedMax(index * 4u, value, ignored);
#endif
}
