import diagnostics.ray_counters;

cbuffer CounterTest : register(b0)
{
    uint overflow;
};

[numthreads(1, 1, 1)]
void ValidateRayCounters()
{
    if (overflow != 0u)
    {
        ray_counter_add(0u, 0xffffffffu);
        ray_counter_add(0u, 2u);
    }
    else
    {
        ray_counter_add(0u, 5u);
    }
    ray_counter_max(13u, 17u);
    ray_counter_max(13u, 4u);
}
