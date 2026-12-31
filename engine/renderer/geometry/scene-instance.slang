module scene_instance;

import materials.material_layers;

// Shared by visibility reconstruction and ray queries. Match InstanceData in scene.h.
public struct GpuSurfaceMaterial
{
    public float4 color_opacity;
    public float4 material_factors;
    public float4 emission_cutoff;
    public uint4 textures;
    public uint2 emissive_sided;
    public GpuMaterialLayers layers;
};

public struct GpuSceneInstance
{
    public float3 axis_x;
    public float3 axis_y;
    public float3 axis_z;
    public float3 normal_x;
    public float3 normal_y;
    public float3 normal_z;
    public float3 origin;
    public uint source_row_orientation;
    public GpuSurfaceMaterial material;
};

public StructuredBuffer<GpuSceneInstance> scene_instances : register(t134);
