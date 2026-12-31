import frame.frame_data;
import frame.raster_surface;
import frame.primary_surface;
import frame.surface_lighting;
import materials.surface_eval;

Texture2D<float> ambient_occlusion : register(t1);

cbuffer PrimaryLightingOptions : register(b1)
{
    uint use_ambient_occlusion;
    uint trace_local_shadows;
    uint filter_local_shadows;
    uint raster_local_shadows;
    uint show_probe_diffuse;
};

LightingTargets ShadePrimaryScreenDiffuse(float4 position : SV_Position, float2 uv : TEXCOORD0)
{
    const int2 pixel = int2(position.xy);
    PrimarySurface primary;
    if (!load_primary(pixel, primary))
    {
        discard;
    }
    Surface surface = {};
    surface.source_row = primary.hit.surface_row;
    surface.position = position;
    surface.world = primary.hit.position;
    const float visibility = primary_visibility(int3(pixel, 0), show_probe_diffuse);
    const float openness = use_ambient_occlusion != 0u ? ambient_occlusion.Load(int3(pixel, 0)) : 1.0;
    return shade_surface(surface, primary_evaluated_material(primary), primary.material.geometric_normal,
            visibility, openness, trace_local_shadows, filter_local_shadows, raster_local_shadows, show_probe_diffuse, false);
}

float4 ShadePrimary(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    return ShadePrimaryScreenDiffuse(position, uv).lighting;
}
