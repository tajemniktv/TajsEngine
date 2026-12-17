cbuffer DepthDimensions : register(b0)
{
    uint2 source_size;
    uint2 target_size;
};

Texture2D<float> source_depth : register(t0);
RWTexture2D<float> target_depth : register(u0);

[numthreads(8, 8, 1)]
void CopyCameraDepth(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= target_size))
    {
        return;
    }
    // Queries clamp to the real viewport before selecting a mip. Padding
    // contributes no samples to the maximum, even for partial edge cells.
    // Real background and invalid camera depths must still prevent rejection.
    float depth = 0.0;
    if (all(id.xy < source_size))
    {
        const float camera_depth = source_depth.Load(int3(id.xy, 0));
        depth = isfinite(camera_depth) ? saturate(camera_depth) : 1.0;
    }
    target_depth[id.xy] = depth;
}

[numthreads(8, 8, 1)]
void ReduceCameraDepth(uint3 id : SV_DispatchThreadID)
{
    if (any(id.xy >= target_size))
    {
        return;
    }
    const uint2 a = min(id.xy * 2u, source_size - 1u);
    const uint2 b = min(a + 1u, source_size - 1u);
    const float maximum = max(max(source_depth.Load(int3(a, 0)), source_depth.Load(int3(b.x, a.y, 0))),
            max(source_depth.Load(int3(a.x, b.y, 0)), source_depth.Load(int3(b, 0))));
    target_depth[id.xy] = maximum;
}
