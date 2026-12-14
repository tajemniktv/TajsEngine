import indirect.screen_reflection_trace;

float4 ScreenReflections(float4 position : SV_Position) : SV_Target
{
    return trace_screen_reflections(position);
}
