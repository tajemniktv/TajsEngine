import frame.frame_data;
import frame.raster_surface;
import frame.surface_lighting;
import materials.surface_eval;

Texture2D<float4> ambient_occlusion : register(t1);

cbuffer LightingOptions : register(b1)
{
    uint use_ambient_occlusion;
    uint trace_local_shadows;
    uint filter_local_shadows;
    uint raster_local_shadows;
    uint show_probe_diffuse;
};

Surface ViewVertex(Vertex input)
{
    return instance_surface(input);
}

#ifdef TAJS_SHADOW_RECEIVER
[earlydepthstencil]
#endif
LightingTargets ShadeScreenDiffuse(Surface input, bool front_face : SV_IsFrontFace)
{
    require_coverage(input, front_face);
    const int3 pixel = int3(int2(input.position.xy), 0);
    const EvaluatedMaterial material = evaluate_material(input, front_face, lighting_needs_emission());
    const float3 geometric_normal = material_geometric_normal(input, front_face);
    const float visibility = primary_visibility(pixel, show_probe_diffuse);
    const float openness = use_ambient_occlusion != 0u ? ambient_occlusion.Load(pixel).r : 1.0;
    return shade_surface(input, material, geometric_normal, visibility, openness,
            trace_local_shadows, filter_local_shadows, raster_local_shadows, show_probe_diffuse, false);
}

#ifdef TAJS_SHADOW_RECEIVER
[earlydepthstencil]
#endif
float4 Shade(Surface input, bool front_face : SV_IsFrontFace) : SV_Target
{
    return ShadeScreenDiffuse(input, front_face).lighting;
}
