cbuffer Frame : register(b0) {
    row_major float4x4 view_projection;
    row_major float4x4 light_view_projection;
    float4 direction_to_light;
};

struct Vertex {
    float3 position : POSITION;
    float3 normal : NORMAL;
    float3 color : COLOR;
};

struct Surface {
    float4 position : SV_Position;
    float3 world : TEXCOORD0;
    float3 normal : TEXCOORD1;
    float3 color : COLOR;
};

Surface ViewVertex(Vertex input) {
    Surface output;
    output.position = mul(float4(input.position, 1.0), view_projection);
    output.world = input.position;
    output.normal = input.normal;
    output.color = input.color;
    return output;
}

Texture2D<float4> pass_input : register(t0);
SamplerState point_clamp : register(s0);
