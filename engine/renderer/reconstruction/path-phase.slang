import frame.frame_data;

// Each anchor fills only its new quadrant. Coarser anchors keep their
// original samples and the final level touches only single pixels.
float4 ResolvePathPhase(float4 position : SV_Position) : SV_Target0
{
    const uint stride = uint(temporal_controls.z);
    const uint index = uint(temporal_controls.w);
    const uint columns = min(uint(round(1.0 / surface_controls.x)), stride);
    const uint2 anchor = uint2(index % columns, index / columns);
    const uint2 pixel = uint2(position.xy);
    const uint2 block = pixel / stride;
    const uint bits = anchor.x | anchor.y;
    const uint span = bits == 0u ? stride : bits & (0u - bits);
    if (any(pixel - block * stride - anchor >= span))
        discard;
    return pass_input.Load(int3(block, 0));
}
