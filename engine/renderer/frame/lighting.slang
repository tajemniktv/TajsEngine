#include "frame.slangh"
#include "../materials/pbr.slangh"

Texture2D<float> ambient_occlusion : register(t1);

cbuffer LightingOptions : register(b1) {
    uint use_ambient_occlusion;
};

float4 Shade(Surface input) : SV_Target {
    const int3 pixel = int3(int2(input.position.xy), 0);
    const float visibility = pass_input.Load(pixel).r;
    const float openness = use_ambient_occlusion != 0 ? ambient_occlusion.Load(pixel) : 1.0;
    const float3 normal = normalize(input.normal);
    const float3 to_view = normalize(camera_position.xyz - input.world);
    const float roughness = input.material.x;
    const float metallic = input.material.y;
    const float3 ambient = pbr_ambient_light(input.color, roughness, metallic, normal, to_view,
                                            float3(0.14, 0.13, 0.12), float3(0.23, 0.28, 0.36));
    const float3 direct = pbr_direct_light(input.color, roughness, metallic, normal, to_view, direction_to_light.xyz) *
                          (float3(2.73, 2.36, 1.82) * visibility);
    return float4(ambient * openness + direct, 1.0);
}
