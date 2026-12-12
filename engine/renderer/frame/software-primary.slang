import frame.frame_data;
import frame.surface_history;
import frame.primary_targets;
import materials.material_sampling;
import materials.pbr;
import transport.ray_query;
import transport.ray_surface;

StructuredBuffer<SurfaceInstance> primary_instances : register(t138);

cbuffer PrimaryCamera : register(b1)
{
    row_major float4x4 centered_inverse_projection;
};

struct TracedPrimaryTargets
{
    PrimaryTargets surface;
    float depth : SV_Depth;
};

TracedPrimaryTargets TracePrimary(float4 position : SV_Position, float2 uv : TEXCOORD0)
{
    TracedPrimaryTargets output = {};
    output.depth = 1.0;
    float3 origin, direction;
    float near_distance, far_distance;
    camera_primary_ray(uv, centered_inverse_projection, origin, direction, near_distance, far_distance);
    const uint2 pixel = uint2(position.xy);
    const uint seed = coverage_hash(pixel.x ^ coverage_hash(pixel.y) ^ coverage_hash(path_options.x + 1u));
    RayHit hit;
    if (path_options.z == 0u || !ray_nearest(origin, direction, near_distance, far_distance,
            hit, true, seed, surface_controls.w == 0.0, true))
    {
        return output;
    }
    const RaySurfaceMaterial material = ray_surface_material(hit, -direction);
    const SurfaceInstance instance = primary_instances[hit.instance];
    const RayGeometryTriangle triangle = ray_triangles[hit.triangle];
    const float3 current_local = triangle.a + hit.barycentrics.x * (triangle.b - triangle.a) +
            hit.barycentrics.y * (triangle.c - triangle.a);
    const float3 local = (instance.has_previous & 2u) != 0u ? hit.previous_local_position : current_local;
    const float4 previous_world = mul(float4(local, 1.0), instance.previous_transform);
    const float4 clip = mul(float4(hit.position, 1.0), view_projection);
    output.depth = saturate(clip.z / clip.w);
    RasterSurface history = {};
    history.surface.position = position;
    history.previous_clip = mul(previous_world, previous_surface_view_projection);
    history.has_previous = instance.has_previous;
    output.surface.shading_normal_roughness = float4(material.pbr.normal, material.pbr.roughness);
    output.surface.geometric_normal = surface_geometry(material.geometric_normal, hit.position, position.xy, output.depth);
    output.surface.motion = project_motion(history);
    output.surface.entity_id = instance.entity_id;
    output.surface.material_reference = pack_primary_reference(hit.instance, hit.front_face, material.pbr.base_color);
    output.surface.coordinates = float4(hit.uv0, hit.uv1);
    output.surface.coat_normal = float4(material.pbr.coat_normal, pbr_tangent_angle(material.pbr.normal, material.pbr.tangent));
    output.surface.vertex_modulation = hit.vertex_color;
    return output;
}
