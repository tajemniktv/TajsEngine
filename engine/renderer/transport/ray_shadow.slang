import frame.frame_data;
import frame.surface_visibility;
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
    const float4 homogeneous = mul(float4(uv * float2(2, -2) + float2(-1, 1), depth, 1),
            inverse_view_projection);
    const float3 world = homogeneous.xyz / homogeneous.w;
    return directional_surface_visibility(world, normal, 1u, 0u, 1.0);
}
