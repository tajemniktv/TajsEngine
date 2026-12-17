import frame.raster_surface;

cbuffer LocalShadowView : register(b1)
{
    row_major float4x4 local_shadow_view_projection;
};

Coverage LocalShadowVertex(Vertex input)
{
    Surface surface = instance_surface(input, false);
    surface.position = mul(float4(surface.world, 1.0), local_shadow_view_projection);
    return surface_coverage(surface);
}
