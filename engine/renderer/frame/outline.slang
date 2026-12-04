import frame.frame_data;

cbuffer Selection : register(b1) {
    float4 box_min;
    float4 box_max;
};

float4 OutlineVertex(uint index : SV_VertexID) : SV_Position {
    const uint edge = index / 2;
    const uint axis = edge / 4;
    const uint side_a = edge & 1;
    const uint side_b = (edge >> 1) & 1;
    float3 corner = 0;
    corner[axis] = index & 1;
    corner[(axis + 1) % 3] = side_a;
    corner[(axis + 2) % 3] = side_b;
    return mul(float4(lerp(box_min.xyz, box_max.xyz, corner), 1.0), view_projection);
}

float4 OutlinePixel() : SV_Target {
    return float4(0.50, 0.89, 0.80, 1.0);
}
