#include "frame.slangh"
#include "../postprocess/display.slangh"

cbuffer Preview : register(b1) {
    uint grayscale;
};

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
    return float4(grayscale != 0 ? value.rrr : display_rgb(value.rgb), 1);
}
