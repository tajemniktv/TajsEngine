cbuffer DepthDimensions : register(b0)
{
    uint2 source_size;
    uint2 target_size;
};

Texture2D<float> source_depth : register(t0);
RWTexture2D<float> target_depth : register(u0);

void reduce_depth(uint2 pixel, bool camera)
{
    if (any(pixel >= target_size))
        return;

    const uint2 a = pixel * 2u;
    const uint2 b = min(a + 1u, source_size - 1u);
    float4 samples = float4(source_depth.Load(int3(a, 0)), source_depth.Load(int3(b.x, a.y, 0)),
            source_depth.Load(int3(a.x, b.y, 0)), source_depth.Load(int3(b, 0)));
    // A nonfinite camera sample must keep the entire cell visible.
    // Later levels consume only sanitized depths.
    if (camera)
        samples = all(isfinite(samples)) ? saturate(samples) : 1.0;
    target_depth[pixel] = max(max(samples.x, samples.y), max(samples.z, samples.w));
}

[numthreads(8, 8, 1)]
void BuildCameraDepthBase(uint3 id : SV_DispatchThreadID)
{
    reduce_depth(id.xy, true);
}

[numthreads(8, 8, 1)]
void ReduceCameraDepth(uint3 id : SV_DispatchThreadID)
{
    reduce_depth(id.xy, false);
}
