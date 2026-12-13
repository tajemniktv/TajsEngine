import frame.frame_data;
import emitters.lights;

Texture2D<float> receiver_depth : register(t142);
Texture2D<float4> receiver_geometry : register(t123);

// A tile holds the 3D bounds of the actual opaque receivers, including
// the normal offset used by primary_surface. Background never expands it.
// A count of 255 sends every pixel back to the full spatial iterator.
uint4 BuildReceiverLights(float4 position : SV_Position) : SV_Target
{
    uint2 dimensions;
    receiver_depth.GetDimensions(dimensions.x, dimensions.y);
    const uint2 first = uint2(position.xy) * 8u;
    const uint2 end = min(first + 8u, dimensions);
    float3 lo = 3.402823466e38;
    float3 hi = -3.402823466e38;
    const uint4 fallback = uint4(255u, 0u, 0u, 0u);
    [loop] for (uint y = first.y; y < end.y; ++y)
    {
        [loop] for (uint x = first.x; x < end.x; ++x)
        {
            const int3 pixel = int3(x, y, 0);
            const float depth = receiver_depth.Load(pixel);
            if (depth >= 1.0)
            {
                continue;
            }
            const float3 world = surface_position(float2(x, y) + 0.5, depth, receiver_geometry.Load(pixel));
            if (!all(isfinite(world)))
            {
                return fallback;
            }
            lo = min(lo, world);
            hi = max(hi, world);
        }
    }
    uint4 packed = 0u;
    if (any(lo > hi))
    {
        return packed;
    }
    // Expand against contraction or reconstruction rounding between PSOs.
    const float3 padding = max(abs(lo), abs(hi)) * 0.000002 + 0.00001;
    lo -= padding;
    hi += padding;
    uint count = 0u;
    uint rows, stride;
    scene_lights.GetDimensions(rows, stride);
    // Row zero is always evaluated as the primary directional light.
    [loop] for (uint row = 1u; row < rows; ++row)
    {
        const AnalyticLight light = scene_lights[row];
        if (light.kind != 0u && light.range > 0.0 &&
                (any(light.position + light.range < lo) || any(light.position - light.range > hi)))
        {
            continue;
        }
        if (++count > 15u || row > 255u)
        {
            return fallback;
        }
        packed[count >> 2u] |= row << ((count & 3u) * 8u);
    }
    packed.x |= count;
    return packed;
}
