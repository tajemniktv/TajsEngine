#include "../materials/surface_eval.slangh"

float4 SurfaceProducts(Surface input, bool front_face : SV_IsFrontFace) : SV_Target {
    require_coverage(input, front_face);
    return float4(shading_normal(input, front_face), roughness_metallic(input).x);
}
