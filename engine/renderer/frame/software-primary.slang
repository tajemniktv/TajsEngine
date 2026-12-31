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

cbuffer PrimaryInspection : register(b2)
{
    uint inspection_channel;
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
    const RaySurfaceMaterial material = ray_surface_material(hit, -direction, false, true, hemisphere_correction());
    const SurfaceInstance instance = primary_instances[hit.surface_row];
    const RayGeometryTriangle triangle = ray_triangle(hit);
    const float3 current_local = triangle.a + hit.barycentrics.x * (triangle.b - triangle.a) +
            hit.barycentrics.y * (triangle.c - triangle.a);
    const float3 local = (instance.has_previous & 2u) != 0u ? hit.previous_local_position : current_local;
    const float4 previous_world = mul(float4(local, 1.0), instance.previous_transform);
    const float4 clip = mul(float4(hit.position, 1.0), view_projection);
    output.depth = saturate(clip.z / clip.w);
    const float4 previous_clip = mul(previous_world, previous_surface_view_projection);
    const SurfaceTargets guides = surface_guides(hit.position, float3(position.xy, output.depth),
            material.geometric_normal, material.pbr.normal, material.pbr.roughness,
            instance.entity_id, previous_clip, instance.has_previous);
    output.surface = pack_primary(guides, hit.surface_row, hit.front_face, float4(hit.uv0, hit.uv1), hit.vertex_color, material.pbr);
    // Inspection replaces only the payload consumed by PrimaryMaterial.
    // Atlas order can change with BVH layout, so preserve the source index.
    if (inspection_channel == 11u)
        output.surface.material_reference.y = hit.source_triangle;
    else if (inspection_channel == 5u)
        output.surface.coordinates = float4(ray_surface_source_normal(hit), 1.0);
    else if (inspection_channel == 6u)
    {
        float3x3 local_to_world;
        output.surface.coordinates = 0.0;
        if (ray_surface_transform(hit, local_to_world))
            output.surface.coordinates = ray_surface_source_tangent(hit, triangle, local_to_world);
    }
    return output;
}
