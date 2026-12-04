module raster_surface;

import frame.frame_data;

public struct Vertex {
    public float3 position : POSITION;
    public float3 normal : NORMAL0;
    public float2 uv : TEXCOORD0;
    public float4 tangent : TANGENT;
    public float2 uv1 : TEXCOORD1;
    public float3 axis_x : TRANSFORM0;
    public float3 axis_y : TRANSFORM1;
    public float3 axis_z : TRANSFORM2;
    public float3 normal_x : NORMAL1;
    public float3 normal_y : NORMAL2;
    public float3 normal_z : NORMAL3;
    public float3 origin : INSTANCE0;
    public uint source_row_orientation : INSTANCE1;
    public float4 color_opacity : COLOR0;
    public float4 material_factors : MATERIAL0;
    public float4 emission_cutoff : MATERIAL1;
    public uint4 textures : MATERIAL2;
    public uint2 emissive_sided : MATERIAL3;
};

public struct Surface {
    public float4 position : SV_Position;
    public float3 world : TEXCOORD0;
    public float3 normal : TEXCOORD1;
    public float4 uv : TEXCOORD2;
    public float4 tangent : TEXCOORD3;
    public nointerpolation float orientation : TEXCOORD4;
    public nointerpolation float4 color_opacity : COLOR0;
    public nointerpolation float4 material_factors : MATERIAL0;
    public nointerpolation float4 emission_cutoff : MATERIAL1;
    public nointerpolation uint4 textures : MATERIAL2;
    public nointerpolation uint2 emissive_sided : MATERIAL3;
};

float3 instance_direction(Vertex input, float3 vector) {
    return vector.x * input.axis_x + vector.y * input.axis_y + vector.z * input.axis_z;
}

public Surface instance_surface(Vertex input) {
    Surface output;
    output.world = instance_direction(input, input.position) + input.origin;
    output.position = mul(float4(output.world, 1.0), view_projection);
    output.normal = normalize(input.normal.x * input.normal_x + input.normal.y * input.normal_y +
                              input.normal.z * input.normal_z);
    output.uv = float4(input.uv, input.uv1);
    output.orientation = (input.source_row_orientation & 0x80000000u) != 0u ? -1.0 : 1.0;
    output.tangent = float4(instance_direction(input, input.tangent.xyz), input.tangent.w * output.orientation);
    output.color_opacity = input.color_opacity;
    output.material_factors = input.material_factors;
    output.emission_cutoff = input.emission_cutoff;
    output.textures = input.textures;
    output.emissive_sided = input.emissive_sided;
    return output;
}
