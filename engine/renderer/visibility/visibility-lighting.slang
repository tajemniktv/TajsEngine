import frame.frame_data;
import frame.raster_surface;
import frame.surface_history;
import frame.surface_lighting;
import materials.surface_eval;
import visibility.visibility_surface;

Texture2D<float> ambient_occlusion : register(t1);

cbuffer VisibilityLightingOptions : register(b1)
{
    uint use_ambient_occlusion;
    uint trace_local_shadows;
    uint filter_local_shadows;
    uint raster_local_shadows;
    uint show_probe_diffuse;
};

LightingTargets ShadeVisibilityScreenDiffuse(float4 pixel : SV_Position)
{
    RasterSurface input;
    SurfaceDerivatives derivatives;
    bool front_face;
    if (!reconstruct_visibility(pixel, input, derivatives, front_face))
    {
        discard;
    }
    // Coverage already selected this triangle. Evaluate its material directly
    // from the native vertex stream, retaining same-triangle quad gradients.
    const EvaluatedMaterial material = evaluate_material(input.surface, front_face, derivatives, lighting_needs_emission());
    const float3 geometric_normal = material_geometric_normal(input.surface, front_face, derivatives);
    const int3 texel = int3(int2(pixel.xy), 0);
    const float visibility = primary_visibility(texel, show_probe_diffuse);
    const float openness = use_ambient_occlusion != 0u ? ambient_occlusion.Load(texel) : 1.0;
    return shade_surface(input.surface, material, geometric_normal, visibility, openness,
            trace_local_shadows, filter_local_shadows, raster_local_shadows, show_probe_diffuse, false);
}

float4 ShadeVisibility(float4 pixel : SV_Position) : SV_Target
{
    return ShadeVisibilityScreenDiffuse(pixel).lighting;
}
