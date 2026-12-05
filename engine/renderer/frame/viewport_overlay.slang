cbuffer OverlayTriangle : register(b1)
{
    float2 first;
    float2 second;
    float2 third;
    uint rgba;
};

float4 OverlayVertex(uint vertex : SV_VertexID) : SV_Position
{
    return float4(vertex == 0 ? first : vertex == 1 ? second : third, 0, 1);
}

float4 OverlayPixel() : SV_Target
{
    return float4(uint4(rgba, rgba >> 8, rgba >> 16, rgba >> 24) & 255u) / 255.0;
}
