module raster_surface;

import frame.frame_data;
import materials.material_layers;

public struct Vertex
{
    public float3 position : POSITION;
    public float3 previous_position : POSITION1;
    public float3 normal : NORMAL0;
    public float2 uv : TEXCOORD0;
    public float4 tangent : TANGENT;
    public float2 uv1 : TEXCOORD1;
    public float4 color : COLOR1;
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
    public float4 dielectric : MATERIAL4;
    public float4 coat : MATERIAL5;
    public float4 sheen : MATERIAL6;
    public float4 transmission : MATERIAL7;
    public float4 attenuation : MATERIAL8;
    public float4 diffuse_transmission : MATERIAL9;
    public uint4 maps0 : MATERIAL10;
    public uint4 maps1 : MATERIAL11;
    public uint4 maps2 : MATERIAL12;
};

public struct Surface
{
    public float4 position : SV_Position;
    public float3 world : TEXCOORD0;
    public float3 normal : TEXCOORD1;
    public float4 uv : TEXCOORD2;
    public float4 tangent : TEXCOORD3;
    public nointerpolation float orientation : TEXCOORD4;
    public nointerpolation uint source_row : TEXCOORD9;
    public float4 color_opacity : COLOR0;
    public float4 vertex_color : COLOR1;
    public nointerpolation float4 material_factors : MATERIAL0;
    public nointerpolation float4 emission_cutoff : MATERIAL1;
    public nointerpolation uint4 textures : MATERIAL2;
    public nointerpolation uint2 emissive_sided : MATERIAL3;
    public nointerpolation float4 dielectric : MATERIAL4;
    public nointerpolation float4 coat : MATERIAL5;
    public nointerpolation float4 sheen : MATERIAL6;
    public nointerpolation float4 transmission : MATERIAL7;
    public nointerpolation float4 attenuation : MATERIAL8;
    public nointerpolation float4 diffuse_transmission : MATERIAL9;
    public nointerpolation uint4 maps0 : MATERIAL10;
    public nointerpolation uint4 maps1 : MATERIAL11;
    public nointerpolation uint4 maps2 : MATERIAL12;
};

public GpuMaterialLayers surface_layers(Surface input)
{
    return
    {
        input.dielectric, input.coat, input.sheen, input.transmission, input.attenuation,
        input.diffuse_transmission, input.maps0, input.maps1, input.maps2
    };
}

float3 instance_direction(Vertex input, float3 vector)
{
    return vector.x * input.axis_x + vector.y * input.axis_y + vector.z * input.axis_z;
}

public Surface instance_surface(Vertex input, bool camera_projection = true)
{
    Surface output;
    output.world = instance_direction(input, input.position) + input.origin;
    output.position = mul(float4(output.world, 1.0), view_projection);
    // Match ray vertices. A missing normal contributes zero during interpolation.
    const float3 normal = input.normal.x * input.normal_x + input.normal.y * input.normal_y + input.normal.z * input.normal_z;
    const float length_squared = dot(normal, normal);
    output.normal = isfinite(length_squared) && length_squared > 1e-20 ? normal * rsqrt(length_squared) : 0.0;
    output.uv = float4(input.uv, input.uv1);
    output.orientation =(input.source_row_orientation & 0x80000000u) != 0u ? -1.0 : 1.0;
    output.source_row = input.source_row_orientation & 0x7fffffffu;
    output.tangent = float4(instance_direction(input, input.tangent.xyz),
            input.tangent.w * output.orientation);
    output.color_opacity = input.color_opacity * input.color;
    output.vertex_color = input.color;
    output.material_factors = input.material_factors;
    output.emission_cutoff = input.emission_cutoff;
    output.textures = input.textures;
    output.emissive_sided = input.emissive_sided;
    output.dielectric = input.dielectric;
    output.coat = input.coat;
    output.sheen = input.sheen;
    output.transmission = input.transmission;
    output.attenuation = input.attenuation;
    output.diffuse_transmission = input.diffuse_transmission;
    output.maps0 = input.maps0;
    output.maps1 = input.maps1;
    output.maps2 = input.maps2;
    // A reflected film projection reverses raster winding but not the physical
    // front of the material or its object-space tangent handedness. Shadow maps
    // use their own unreflected projections and opt out of this correction.
    if (camera_projection && camera_clip_distances.w != 0.0)
    {
        output.orientation = -output.orientation;
    }
    return output;
}

// Depth, identity and shadow passes only interpolate coverage. Material
// decoding and winding follow the same surface as the full raster path.
public struct Coverage
{
    public float4 position : SV_Position;
    public float4 uv : TEXCOORD0;
    public float opacity : COLOR0;
    public nointerpolation float cutoff : TEXCOORD1;
    public nointerpolation uint texture_index : TEXCOORD2;
    public nointerpolation uint source_row : TEXCOORD3;
    public nointerpolation uint flags : TEXCOORD4;
};

public Coverage surface_coverage(Surface input)
{
    Coverage output;
    output.position = input.position;
    output.uv = input.uv;
    output.opacity = input.color_opacity.w;
    output.cutoff = input.emission_cutoff.w;
    output.texture_index = input.textures.x;
    output.source_row = input.source_row;
    const GpuMaterialLayers layers = surface_layers(input);
    output.flags = (input.orientation < 0.0 ? 1u : 0u) | (input.emissive_sided.y != 0u ? 2u : 0u) |
            (material_is_null_interface(layers) ? 4u : 0u) | (material_is_blended(layers) ? 8u : 0u);
    return output;
}

public bool coverage_blended(Coverage input)
{
    return (input.flags & 8u) != 0u;
}
