import frame.frame_data;
import frame.atmosphere_view;

Texture2D<float4> reflected_radiance : register(t1);
Texture2D<float> camera_depth : register(t2);

cbuffer CompositionOptions : register(b1)
{
    uint include_reflections;
    float reflection_weight;
};

float4 ComposeRadiance(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    const int3 pixel = int3(int2(position.xy), 0);
    float3 color = pass_input.Load(pixel).rgb;
    if (include_reflections != 0u)
    {
        const float4 reflection = reflected_radiance.Load(pixel);
        const float3 transmission = surface_atmosphere_transmittance(position.xy, camera_depth.Load(pixel));
        color += transmission * reflection.rgb * (reflection.a * reflection_weight);
    }
    // Alpha carries view-layer reactivity, not background opacity. Ordered blending
    // accumulates it independently of the scene-linear radiance in RGB.
    return float4(color, 0.0);
}
