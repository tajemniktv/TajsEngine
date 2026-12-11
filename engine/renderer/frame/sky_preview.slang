import frame.frame_data;
import frame.atmosphere_view;
import emitters.environment;

cbuffer SkyCamera : register(b1)
{
    row_major float4x4 centered_inverse_projection;
};

float4 SkyPreview(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    float3 origin, direction;
    float near_distance, far_distance;
    camera_primary_ray(uv, centered_inverse_projection, origin, direction, near_distance, far_distance);
    return float4(view_atmosphere(visible_environment_radiance(direction), origin, direction, -1.0), 1);
}
