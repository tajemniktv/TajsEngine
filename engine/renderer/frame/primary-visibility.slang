import frame.frame_data;
import frame.primary_surface;
import frame.surface_visibility;

cbuffer PrimaryVisibilityOptions : register(b1)
{
    uint trace_shadows;
    uint filter_shadows;
    float filter_scale;
};

float PrimaryVisibility(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    const int2 pixel = int2(position.xy);
    const float depth = primary_depth.Load(int3(pixel, 0));
    if (depth >= 1.0)
    {
        return 1.0;
    }
    const float4 geometry = primary_geometric_normal.Load(int3(pixel, 0));
    return directional_surface_visibility(surface_position(position.xy, depth, geometry), normalize(geometry.xyz),
            trace_shadows, filter_shadows, filter_scale,
            trace_shadows != 0u && filter_shadows == 0u ? geometry.xyz : primary_shading_normal.Load(int3(pixel, 0)).xyz, position.xy);
}
