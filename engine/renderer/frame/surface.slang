import frame.frame_data;
import frame.raster_surface;
import materials.surface_eval;

struct SurfaceInstance
{
    row_major float4x4 previous_transform;
    uint2 entity_id;
    uint has_previous;
    uint padding;
};

StructuredBuffer<SurfaceInstance> surface_instances : register(t0, space2);

struct RasterSurface
{
    Surface surface;
    float4 previous_clip : TEXCOORD5;
    nointerpolation uint2 entity_id : TEXCOORD6;
    nointerpolation uint has_previous : TEXCOORD7;
};

RasterSurface SurfaceVertex(Vertex input)
{
    RasterSurface output;
    output.surface = instance_surface(input);
    const SurfaceInstance instance = surface_instances[input.source_row_orientation & 0x7fffffffu];
    const float4 previous_world = mul(float4(input.position, 1.0), instance.previous_transform);
    output.previous_clip = mul(previous_world, previous_surface_view_projection);
    output.entity_id = instance.entity_id;
    output.has_previous = instance.has_previous;
    return output;
}

struct SurfaceTargets
{
    float4 shading_normal_roughness : SV_Target0;
    float4 geometric_normal : SV_Target1;
    float4 motion : SV_Target2;
    uint2 entity_id : SV_Target3;
};

float4 project_motion(RasterSurface input)
{
    const float4 previous = input.previous_clip;
    if (surface_controls.z == 0.0 || input.has_previous == 0u || previous.w <= 0.0 || !all(isfinite(
                            previous)))
    {
        return 0.0;
    }
    const float3 previous_ndc = previous.xyz / previous.w;
    const float2 previous_uv = previous_ndc.xy * float2(0.5, -0.5) + 0.5;
    if (any(previous_uv < 0.0) || any(
                    previous_uv >= 1.0) || previous_ndc.z < 0.0 || previous_ndc.z > 1.0)
    {
        return 0.0;
    }
    const float2 current_uv = input.surface.position.xy * surface_controls.xy;
    return float4(previous_uv - current_uv, previous_ndc.z, 1.0);
}

SurfaceTargets SurfaceProducts(RasterSurface input, bool front_face : SV_IsFrontFace)
{
    require_coverage(input.surface, front_face);
    SurfaceTargets output;
    output.shading_normal_roughness = float4(shading_normal(input.surface, front_face),
            roughness_metallic(input.surface).x);
    output.geometric_normal = float4(material_geometric_normal(input.surface, front_face), 1.0);
    output.motion = project_motion(input);
    output.entity_id = input.entity_id;
    return output;
}
