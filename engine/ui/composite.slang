struct Vertex
{
    float2 position : POSITION;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
    uint mode : TEXCOORD1;
    float3 shape : TEXCOORD2;
    float4 stroke : COLOR1;
    float2 corner : TEXCOORD3;
};

struct Varyings
{
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
    nointerpolation uint mode : TEXCOORD1;
    nointerpolation float3 shape : TEXCOORD2;
    nointerpolation float4 stroke : COLOR1;
    float2 corner : TEXCOORD3;
};

Texture2D<float4> source : register(t0);
SamplerState linearClamp : register(s0);

[shader("vertex")]
Varyings UiCompositeVertex(Vertex vertex)
{
    return
    {
        float4(vertex.position, 0,
                1), vertex.uv, vertex.color, vertex.mode, vertex.shape, vertex.stroke, vertex.corner
    };
}

float cornerDistance(Varyings input)
{
    float radius = input.shape.z;
    float2 side = abs(input.corner * input.shape.xy) -(input.shape.xy - radius);
    float2 squared = max(side, 0) * max(side, 0);
    // A superellipse corner eases into each straight edge with continuous curvature.
    return sqrt(sqrt(dot(squared, squared))) + min(max(side.x, side.y), 0) - radius;
}

[shader("fragment")]
float4 UiCompositePixel(Varyings input) : SV_Target0
{
    if (input.mode == 12)
    {
        float distance = cornerDistance(input);
        float coverage = saturate(0.5 - distance / max(fwidth(distance), 0.001));
        return float4(0, 0, 0, coverage);
    }
    if (input.mode == 2)
        return float4(input.color.rgb, input.color.a * source.Sample(linearClamp, input.uv).r);
    if (input.mode == 1 || input.mode == 3 || input.mode == 9 || input.mode == 11)
    {
        bool premultiplied = input.mode >= 8;
        float4 texel = source.Sample(linearClamp, input.uv);
        if (input.mode == 3 || input.mode == 11)
        {
            float3 rgb = saturate(texel.rgb);
            texel.rgb = lerp(12.92 * rgb, 1.055 * pow(rgb, 1.0 / 2.4) - 0.055, step(0.0031308,
                            rgb));
        }
        if (input.shape.z > 0)
        {
            float distance = cornerDistance(input);
            float coverage = saturate(0.5 - distance / max(fwidth(distance), 0.001));
            if (premultiplied) texel *= coverage;
            else texel.a *= coverage;
        }
        if (premultiplied)
            return float4(input.color.rgb * input.color.a * texel.rgb, input.color.a * texel.a);
        return input.color * texel;
    }
    if (input.mode == 4)
    {
        float distance = cornerDistance(input);
        float pixelWidth = max(fwidth(distance), 0.001);
        float coverage = saturate(0.5 - distance / pixelWidth);
        float inner = input.stroke.a > 0 ? saturate(0.5 -(distance + 1) / pixelWidth) : coverage;
        float fillAlpha = input.color.a * inner;
        float strokeAlpha = input.stroke.a *(coverage - inner);
        // Fill and stroke cover separate parts of the same pixel.
        float opacity = fillAlpha + strokeAlpha;
        return float4((input.color.rgb * fillAlpha + input.stroke.rgb * strokeAlpha) / max(opacity,
                        0.00001), opacity);
    }
    return input.color;
}
