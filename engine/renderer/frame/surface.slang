#include "../materials/surface_eval.slangh"

struct SurfaceTargets {
    float4 shading_normal_roughness : SV_Target0;
    float4 geometric_normal : SV_Target1;
};

SurfaceTargets SurfaceProducts(Surface input, bool front_face : SV_IsFrontFace) {
    require_coverage(input, front_face);
    SurfaceTargets output;
    output.shading_normal_roughness = float4(shading_normal(input, front_face), roughness_metallic(input).x);
    output.geometric_normal = float4(material_geometric_normal(input, front_face), 1.0);
    return output;
}
