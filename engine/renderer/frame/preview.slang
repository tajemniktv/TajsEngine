#include "frame.slangh"
#include "../postprocess/display.slangh"

cbuffer Preview : register(b1) {
    uint preview_mode;
    float exposure_ev;
    uint composite_reflections;
    float camera_near;
    float camera_far;
    float reflection_strength;
};

Texture2D<float4> reflected_light : register(t1);

struct PreviewVertexOutput {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
};

PreviewVertexOutput PreviewVertex(uint index : SV_VertexID) {
    PreviewVertexOutput output;
    output.uv = float2((index << 1) & 2, index & 2);
    output.position = float4(output.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return output;
}

float4 PreviewPixel(PreviewVertexOutput input) : SV_Target {
    const float4 value = pass_input.SampleLevel(point_clamp, input.uv, 0);
    if (preview_mode == 1) {
        return float4(value.rrr, 1);
    }
    if (preview_mode == 2) {
        if (value.r >= 1.0) {
            return float4(0.0, 0.0, 0.0, 1.0);
        }
        const float distance = camera_near * camera_far /
                               (camera_far - value.r * (camera_far - camera_near));
        const float shade = saturate(1.0 - log2(1.0 + distance) / log2(1.0 + camera_far));
        return float4(shade.xxx, 1.0);
    }
    if (preview_mode == 3) {
        const float3 normal_color = dot(value.xyz, value.xyz) > 0.25 ? 0.5 + 0.5 * value.xyz : float3(0.0);
        return float4(normal_color, 1);
    }
    if (preview_mode == 5) {
        return float4(linear_to_srgb(saturate(value.rgb)), 1);
    }
    float3 light = value.rgb;
    if (preview_mode == 4) {
        light *= value.a;
    } else if (composite_reflections != 0) {
        const float4 reflection = reflected_light.Load(int3(int2(input.position.xy), 0));
        light += reflection.rgb * (reflection.a * reflection_strength);
    }
    return float4(display_rgb(light * exp2(exposure_ev)), 1);
}
