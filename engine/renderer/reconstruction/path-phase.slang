import frame.frame_data;

Texture2D<float4> previous_path : register(t1);

float4 ResolvePathPhase(float4 position : SV_Position) : SV_Target0
{
    uint width, height;
    previous_path.GetDimensions(width, height);
    const uint stride = uint(temporal_controls.z);
    const uint phase = uint(temporal_controls.w);
    const uint columns = min(width, stride);
    const uint2 offset = uint2(phase % columns, phase / columns);
    const uint2 pixel = uint2(position.xy);
    const uint2 block = pixel / stride;
    if (any(pixel != block * stride + offset))
    {
        // After initialization only write the newly traced pixels. A changing
        // camera gets a complete coarse preview from phase zero. Later batches
        // start from the last complete image, including its light proposal IDs.
        if (phase != 0u)
            discard;
        if (path_options.x != 0u)
            return previous_path.Load(int3(pixel, 0));
    }
    return pass_input.Load(int3(block, 0));
}
