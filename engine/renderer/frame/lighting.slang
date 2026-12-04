#include "frame.slangh"

Texture2D<float> ambient_occlusion : register(t1);

cbuffer LightingOptions : register(b1) {
    uint use_ambient_occlusion;
};

float4 Shade(Surface input) : SV_Target {
    const int3 pixel = int3(int2(input.position.xy), 0);
    const float visibility = pass_input.Load(pixel).r;
    const float openness = use_ambient_occlusion != 0 ? ambient_occlusion.Load(pixel) : 1.0;
    const float3 normal = normalize(input.normal);
    const float diffuse = saturate(dot(normal, direction_to_light.xyz));
    const float sky = 0.5 + 0.5 * normal.y;
    const float3 ambient = lerp(float3(0.14, 0.13, 0.12), float3(0.23, 0.28, 0.36), sky);
    const float3 direct = float3(0.87, 0.75, 0.58) * (diffuse * visibility);
    const float3 linear_color = saturate(input.color * (ambient * openness + direct));
    return float4(pow(linear_color, 1.0 / 2.2), 1.0);
}
