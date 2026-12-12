import frame.frame_data;
import indirect.screen_diffuse;

Texture2D<float4> reflected_radiance : register(t1);

cbuffer CompositionOptions : register(b1)
{
    uint include_reflections;
    float reflection_weight;
    float ssil_radius;
    float ssil_strength;
};

float4 compose_radiance(float2 position, bool screen_diffuse)
{
    const int3 pixel = int3(int2(position), 0);
    float3 color = pass_input.Load(pixel).rgb;
    if (screen_diffuse)
    {
        color = compose_screen_diffuse(color, position, ssil_radius, ssil_strength);
    }
    if (include_reflections != 0u)
    {
        const float4 reflection = reflected_radiance.Load(pixel);
        color += reflection.rgb * (reflection.a * reflection_weight);
    }
    // Alpha carries view-layer reactivity, not background opacity. Ordered blending
    // accumulates it independently of the scene-linear radiance in RGB.
    return float4(color, 0.0);
}

float4 ComposeRadiance(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    return compose_radiance(position.xy, false);
}

float4 ComposeScreenDiffuse(float4 position : SV_Position, float2 uv : TEXCOORD0) : SV_Target
{
    return compose_radiance(position.xy, true);
}
