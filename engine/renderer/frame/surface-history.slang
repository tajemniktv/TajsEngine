module surface_history;

import frame.frame_data;
import frame.raster_surface;
import reconstruction.temporal_guides;

public struct SurfaceInstance
{
    public row_major float4x4 previous_transform;
    public uint2 entity_id;
    // Bit 0: this view has corresponding history. Bit 1: use the exact previous
    // deformation stream. Paused poses keep bit 1 clear and use current vertices.
    // Bits 2-3 carry PageResidency for the current published row.
    // Bits 4-30 encode first simplified triangle + 1 (zero for all exact).
    // Bit 31 requests convex receiver correction on separate camera pages.
    public uint has_previous;
    public uint geometry_offset;
    // A separate opaque ray source in this publication, or 0xffffffff.
    public uint ray_source;
};

public bool simplified_face(uint flags, uint primitive)
{
    const uint start = (flags >> 4u) & 0x07ffffffu;
    return start != 0u && primitive >= start - 1u;
}

StructuredBuffer<SurfaceInstance> surface_instances : register(t0, space2);

public struct RasterSurface
{
    public Surface surface;
    public float4 previous_clip : TEXCOORD5;
    public nointerpolation uint2 entity_id : TEXCOORD6;
    public nointerpolation uint has_previous : TEXCOORD7;
};

public RasterSurface surface_vertex(Vertex input)
{
    RasterSurface output;
    output.surface = instance_surface(input);
    const SurfaceInstance instance = surface_instances[output.surface.source_row];
    const float3 previous_local = (instance.has_previous & 2u) != 0u ? input.previous_position : input.position;
    const float4 previous_world = mul(float4(previous_local, 1.0), instance.previous_transform);
    output.previous_clip = mul(previous_world, previous_surface_view_projection);
    output.entity_id = instance.entity_id;
    output.has_previous = instance.has_previous;
    return output;
}

public float4 project_motion(float2 pixel, float4 previous_clip, uint has_previous)
{
    if (surface_controls.z == 0.0 || (has_previous & 1u) == 0u)
        return 0.0;
    return guide_surface_motion(pixel * surface_controls.xy, previous_clip);
}
