module surface_history;

import frame.frame_data;
import frame.raster_surface;

public struct SurfaceInstance
{
    public row_major float4x4 previous_transform;
    public uint2 entity_id;
    // Bit 0: this view has corresponding history. Bit 1: use the exact previous
    // deformation stream. Paused poses keep bit 1 clear and use current vertices.
    public uint has_previous;
    public uint geometry_offset;
};

StructuredBuffer<SurfaceInstance> surface_instances : register(t0, space2);

public struct RasterSurface
{
    public Surface surface;
    public float4 previous_clip : TEXCOORD5;
    public nointerpolation uint2 entity_id : TEXCOORD6;
    public nointerpolation uint has_previous : TEXCOORD7;
    public nointerpolation uint source_row : TEXCOORD8;
};

public RasterSurface surface_vertex(Vertex input)
{
    RasterSurface output;
    output.surface = instance_surface(input);
    const SurfaceInstance instance = surface_instances[input.source_row_orientation & 0x7fffffffu];
    const float3 previous_local = (instance.has_previous & 2u) != 0u ? input.previous_position : input.position;
    const float4 previous_world = mul(float4(previous_local, 1.0), instance.previous_transform);
    output.previous_clip = mul(previous_world, previous_surface_view_projection);
    output.entity_id = instance.entity_id;
    output.has_previous = instance.has_previous;
    output.source_row = input.source_row_orientation & 0x7fffffffu;
    return output;
}

public float4 project_motion(RasterSurface input)
{
    const float4 previous = input.previous_clip;
    if (surface_controls.z == 0.0 || input.has_previous == 0u || previous.w <= 0.0 || !all(isfinite(
                            previous)))
    {
        return 0.0;
    }
    const float3 previous_ndc = previous.xyz / previous.w;
    const float2 previous_uv = previous_ndc.xy * float2(0.5, -0.5) + 0.5;
    if (any(previous_uv < 0.0) || any(
                    previous_uv >= 1.0) || previous_ndc.z < 0.0 || previous_ndc.z > 1.0)
    {
        return 0.0;
    }
    const float2 current_uv = input.surface.position.xy * surface_controls.xy;
    return float4(previous_uv - current_uv, previous_ndc.z, 1.0);
}
