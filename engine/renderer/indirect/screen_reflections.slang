import indirect.screen_reflection_trace;

Texture2D<float4> reflection_source : register(t2);

float4 ScreenReflections(float4 position : SV_Position) : SV_Target
{
    return trace_screen_reflections(position, reflection_source);
}
