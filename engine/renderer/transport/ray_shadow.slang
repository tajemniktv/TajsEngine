import frame.frame_data;
import transport.ray_query;
import emitters.lights;

cbuffer ShadowReceiverCamera : register(b1)
{
    row_major float4x4 inverse_view_projection;
};
Texture2D<float4> geometric_normals : register(t123);

float RayVisibility(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target0
{
    const int3 pixel = int3(int2(position.xy), 0);
    const float depth = pass_input.Load(pixel).r;
    if (depth >= 1.0)
    {
        return 0.12;
    }
    if (!directional_shadows_enabled())
    {
        return 1.0;
    }
    const float3 normal = normalize(geometric_normals.Load(pixel).xyz);
    const float3 direction = direction_to_light.xyz;
    if (dot(normal, direction) <= 0.0)
    {
        return 0.0;
    }
    const float4 homogeneous = mul(float4(uv * float2(2, -2) + float2(-1, 1), depth, 1),
            inverse_view_projection);
    const float3 world = homogeneous.xyz / homogeneous.w;
    const float bias = world_ray_bias(world);
    const float3 origin = world +(normal + direction) * bias;
    return ray_shadowed(origin, direction, 0.0, 3.402823e38) ? 0.0 : 1.0;
}
