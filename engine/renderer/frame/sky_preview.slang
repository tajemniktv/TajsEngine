#include "frame.slangh"
#include "../emitters/environment.slangh"

cbuffer SkyCamera : register(b1) {
    row_major float4x4 inverse_view_projection;
};

float4 SkyPreview(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0 {
    const float2 ndc = uv * float2(2, -2) + float2(-1, 1);
    const float4 world = mul(float4(ndc, 1, 1), inverse_view_projection);
    return float4(environment_radiance(normalize(world.xyz / world.w - camera_position.xyz)), 1);
}
