#include "../materials/surface_eval.slangh"
#include "../materials/pbr.slangh"

Texture2D<float> ambient_occlusion : register(t1);

cbuffer LightingOptions : register(b1) {
    uint use_ambient_occlusion;
};

float4 Shade(Surface input, bool front_face : SV_IsFrontFace) : SV_Target {
    require_coverage(input, front_face);
    const int3 pixel = int3(int2(input.position.xy), 0);
    const float visibility = pass_input.Load(pixel).r;
    const float openness = use_ambient_occlusion != 0 ? ambient_occlusion.Load(pixel) : 1.0;
    const EvaluatedMaterial material = evaluate_material(input, front_face);
    const float3 view = normalize(camera_position.xyz - input.world);
    const float3 ambient = pbr_ambient_light(material.base_color, material.roughness, material.metallic,
                                            material.normal, view, float3(0.14, 0.13, 0.12), float3(0.23, 0.28, 0.36));
    const float3 direct = pbr_direct_light(material.base_color, material.roughness, material.metallic,
                                          material.normal, view, direction_to_light.xyz) *
                          (float3(2.73, 2.36, 1.82) * visibility);
    return float4(ambient * (material.ao * openness) + direct + material.emission, 1);
}
