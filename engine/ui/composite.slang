struct Vertex
{
    float2 position : POSITION;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
    uint mode : TEXCOORD1;
    float3 shape : TEXCOORD2;
};

struct Varyings
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
    nointerpolation uint mode : TEXCOORD1;
    nointerpolation float3 shape : TEXCOORD2;
};

Texture2D<float4> source : register(t0);
SamplerState linearClamp : register(s0);

[shader("vertex")]
Varyings UiCompositeVertex(Vertex vertex)
{
    return {float4(vertex.position, 0, 1), vertex.uv, vertex.color, vertex.mode, vertex.shape};
}

[shader("fragment")]
float4 UiCompositePixel(Varyings input) : SV_Target0
{
    if (input.mode == 1)
        return input.color * source.Sample(linearClamp, input.uv);
    if (input.mode == 2)
        return float4(input.color.rgb, input.color.a * source.Sample(linearClamp, input.uv).r);
    if (input.mode == 3)
    {
        float4 texel = source.Sample(linearClamp, input.uv);
        float3 rgb = saturate(texel.rgb);
        rgb = lerp(12.92 * rgb, 1.055 * pow(rgb, 1.0 / 2.4) - 0.055, step(0.0031308, rgb));
        return input.color * float4(rgb, texel.a);
    }
    if (input.mode == 4)
    {
        float radius = input.shape.z;
        float2 side = abs((input.uv * 2 - 1) * input.shape.xy) - (input.shape.xy - radius);
        float distance = length(max(side, 0)) + min(max(side.x, side.y), 0) - radius;
        float coverage = saturate(0.5 - distance / max(fwidth(distance), 0.001));
        return float4(input.color.rgb, input.color.a * coverage);
    }
    return input.color;
}
