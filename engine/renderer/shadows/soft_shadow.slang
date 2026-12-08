import frame.frame_data;
import frame.raster_surface;
import materials.surface_eval;
import shadows.directional_cascades;
import emitters.lights;

cbuffer ShadowFilter : register(b1)
{
    float filter_scale;
};

float SoftVisibility(Surface input, bool front_face : SV_IsFrontFace) : SV_Target
{
    require_coverage(input, front_face);
    if (!directional_shadows_enabled())
    {
        return 1.0;
    }
    const float3 normal = material_geometric_normal(input, front_face);
    return dot(normal, direction_to_light.xyz) <= 0.0 ? 0.0 : directional_visibility(input.world, normal, 2u, filter_scale);
}
