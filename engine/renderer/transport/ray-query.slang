module ray_query;

import materials.material_sampling;
import materials.material_layers;
import diagnostics.ray_counters;

struct RayBvhNode
{
    float3 minimum;
    uint left_or_first;
    float3 maximum;
    uint right_or_count;
};

public struct RayGeometryTriangle
{
    public float3 a;
    public uint source_triangle;
    public float3 b;
    public uint normal_a;
    public float3 c;
    public uint normal_b;
    public float2 uv0_a, uv0_b, uv0_c;
    public float2 uv1_a, uv1_b, uv1_c;
    public uint normal_c;
    public float4 color_a, color_b, color_c;
    public float3 previous_a, previous_b, previous_c;
    public uint tangent_a, tangent_b, tangent_c;
};

public struct RayGpuInstance
{
    public row_major float4x4 world_to_local;
    public uint blas_root;
    public int orientation_sign;
    public uint casts_shadows;
    public uint padding;
};

public struct RayGpuMaterial
{
    public float4 color_opacity;
    public float4 material_factors;
    public float4 emission_cutoff;
    public uint4 textures;
    public uint2 emissive_sided;
    public GpuMaterialLayers layers;
};

StructuredBuffer<RayBvhNode> tlas_nodes : register(t2);
public StructuredBuffer<RayGeometryTriangle> ray_triangles : register(t3);
StructuredBuffer<RayBvhNode> blas_nodes : register(t117);
public StructuredBuffer<RayGpuInstance> ray_instances : register(t118);
public StructuredBuffer<RayGpuMaterial> ray_materials : register(t119);

static const uint ray_leaf_flag = 0x80000000u;
static const uint ray_stack_size = 32; // Builders split to depth 31 at most.

public struct RayHit
{
    public float3 position;
    public float3 previous_local_position;
    public float3 geometric_normal;
    public float2 uv0;
    public float2 uv1;
    public float4 vertex_color;
    public float2 barycentrics;
    public float distance;
    public uint instance;
    public uint triangle;
    public uint source_triangle;
    public bool front_face;
};

struct RaySegment
{
    float3 origin;
    float3 direction;
    float3 inverse_direction;
    float minimum;
    uint coverage_seed;
};

struct RayWork
{
    uint node;
    float entry;
};

struct RayCandidate
{
    uint instance;
    uint triangle;
    float distance;
    float2 barycentrics;
    bool front_face;
};

RaySegment ray_segment(float3 origin, float3 direction, float minimum, uint coverage_seed = 0u)
{
    RaySegment ray;
    ray.origin = origin;
    ray.direction = direction;
    ray.inverse_direction = float3(direction.x == 0.0 ? 0.0 : rcp(direction.x),
            direction.y == 0.0 ? 0.0 : rcp(direction.y),
            direction.z == 0.0 ? 0.0 : rcp(direction.z));
    ray.minimum = minimum;
    ray.coverage_seed = coverage_seed;
    return ray;
}

uint ray_coverage_seed(float3 origin, float3 direction, uint sample_seed)
{
    const uint3 o = asuint(origin);
    const uint3 d = asuint(direction);
    return coverage_hash(sample_seed ^ coverage_hash(o.x) ^ coverage_hash(o.y + 1u) ^
            coverage_hash(o.z + 2u) ^ coverage_hash(d.x + 3u) ^ coverage_hash(d.y + 4u) ^ coverage_hash(d.z + 5u));
}

bool ray_intersects_bounds(RaySegment ray, RayBvhNode node, float maximum, out float entry)
{
    ray_counter_add(2u);
    entry = ray.minimum;
    [unroll] for (uint axis = 0; axis < 3; ++axis)
    {
        const float origin = ray.origin[axis];
        if (ray.direction[axis] == 0.0)
        {
            if (origin < node.minimum[axis] || origin > node.maximum[axis])
            {
                return false;
            }
            continue;
        }
        const float low = node.minimum[axis] - origin;
        const float high = node.maximum[axis] - origin;
        const float first = low == 0.0 ? 0.0 : low * ray.inverse_direction[axis];
        const float last = high == 0.0 ? 0.0 : high * ray.inverse_direction[axis];
        entry = max(entry, min(first, last));
        maximum = min(maximum, max(first, last));
    }
    return entry <= maximum;
}

void ray_queue_children(RaySegment ray, RayBvhNode parent, StructuredBuffer<RayBvhNode> nodes,
        float maximum,
        inout uint pending, inout RayWork stack[ray_stack_size])
{
    const uint left = parent.left_or_first;
    const uint right = parent.right_or_count;
    float left_entry, right_entry;
    const bool hits_left = ray_intersects_bounds(ray, nodes[left], maximum, left_entry);
    const bool hits_right = ray_intersects_bounds(ray, nodes[right], maximum, right_entry);
    if (hits_left && hits_right)
    {
        if (left_entry <= right_entry)
        {
            stack[pending++] =
            {
                right, right_entry
            };
            stack[pending++] =
            {
                left, left_entry
            };
        }
        else
        {
            stack[pending++] =
            {
                left, left_entry
            };
            stack[pending++] =
            {
                right, right_entry
            };
        }
    }
    else if (hits_left)
    {
        stack[pending++] =
        {
            left, left_entry
        };
    }
    else if (hits_right)
    {
        stack[pending++] =
        {
            right, right_entry
        };
    }
}

float2 ray_interpolate_uv(float2 a, float2 b, float2 c, float2 barycentrics)
{
    return a + barycentrics.x *(b - a) + barycentrics.y *(c - a);
}

bool ray_material_is_constant_metal(RayGpuMaterial material)
{
    return material.material_factors.y == 1.0 && material.textures.y == 0u;
}

public bool ray_material_has_connection_boundary(GpuMaterialLayers layers)
{
    return material_has_explicit_boundary(layers) ||
            (!material_is_unlit(layers) && (layers.transmission.y > 0.0 || layers.transmission.x > 0.0));
}

public float4 ray_vertex_color(RayGeometryTriangle triangle, float2 barycentrics)
{
    return triangle.color_a + barycentrics.x * (triangle.color_b - triangle.color_a) +
            barycentrics.y * (triangle.color_c - triangle.color_a);
}

bool ray_intersects_triangle(RaySegment ray, RayGeometryTriangle triangle, RayGpuMaterial material,
        float maximum,
        bool reverse_sidedness, bool optical_boundaries,
        out float distance, out float2 barycentrics, out bool front_face,
        float2 visible_range = float2(0.0, 3.402823466e38))
{
    ray_counter_add(3u);
    distance = 0.0;
    barycentrics = 0.0;
    front_face = false;
    if (!optical_boundaries && material_is_null_interface(material.layers))
    {
        return false;
    }
    const float3 edge_ab = triangle.b - triangle.a;
    const float3 edge_ac = triangle.c - triangle.a;
    const float3 perpendicular = cross(ray.direction, edge_ac);
    const float determinant = dot(edge_ab, perpendicular);
    // The ray is in mesh space. The determinant already excludes the instance's mirror.
    front_face = determinant > 0.0;
    const bool volume_boundary = optical_boundaries && (material_has_explicit_boundary(material.layers) || (!material_is_unlit(material.layers) &&
            !ray_material_is_constant_metal(material) && material.layers.transmission.y > 0.0 &&
            (material.layers.transmission.x > 0.0 || material.layers.attenuation.w > 0.0)));
    if (determinant == 0.0 || !isfinite(
                    determinant) ||(material.emissive_sided.y == 0u && !volume_boundary && front_face == reverse_sidedness))
    {
        return false;
    }
    const float3 relative_origin = ray.origin - triangle.a;
    const float3 origin_cross = cross(relative_origin, edge_ab);
    const float inverse_determinant = rcp(determinant);
    const float u = dot(relative_origin, perpendicular) * inverse_determinant;
    const float v = dot(ray.direction, origin_cross) * inverse_determinant;
    const float t = dot(edge_ac, origin_cross) * inverse_determinant;
    const float tolerance = 1.0e-6;
    if (!(u >= -tolerance && v >= -tolerance && u + v <= 1.0 + tolerance && t >= ray.minimum && t <= maximum))
    {
        return false;
    }
    if ((t < visible_range.x || t > visible_range.y) && !material_has_explicit_boundary(material.layers))
    {
        return false;
    }
    barycentrics = float2(u, v);
    const float cutoff = material.emission_cutoff.w;
    const bool blended = material_is_blended(material.layers);
    if (cutoff > 0.0 || blended)
    {
        const uint binding = material.textures.x;
        const float2 uv = !texture_uses_second_uv(binding) ?
        ray_interpolate_uv(triangle.uv0_a, triangle.uv0_b, triangle.uv0_c, barycentrics) :
        ray_interpolate_uv(triangle.uv1_a, triangle.uv1_b, triangle.uv1_c, barycentrics);
        const float opacity = saturate(material.color_opacity.w * ray_vertex_color(triangle, barycentrics).w * sample_alpha(binding, uv));
        if (opacity < cutoff || (blended && opacity <= coverage_sample(ray.coverage_seed ^ coverage_hash(triangle.source_triangle))))
        {
            ray_counter_add(4u);
            return false;
        }
    }
    distance = t;
    ray_counter_add(7u);
    return true;
}

bool ray_walk_mesh(RaySegment world, uint instance_slot, bool optical_boundaries, bool opaque_only, bool skip_null, bool shadow_query,
        float2 visible_range, bool ignore_occluders,
        inout RayCandidate candidate)
{
    const RayGpuMaterial material = ray_materials[instance_slot];
    const RayGpuInstance instance = ray_instances[instance_slot];
    // Ordinary nonblocking surfaces do not change a light connection's medium.
    // Skip them in the BVH rather than spending the finite boundary-crossing
    // budget. Optical/volume interfaces remain visible even without shadows.
    if (shadow_query && (ignore_occluders || instance.casts_shadows == 0u) &&
            !ray_material_has_connection_boundary(material.layers))
    {
        return false;
    }
    if (skip_null && material_is_null_interface(material.layers))
    {
        return false;
    }
    if (opaque_only && (material_is_null_interface(material.layers) || material_is_blended(material.layers) ||
            (!material_is_unlit(material.layers) && !ray_material_is_constant_metal(material) &&
                    material.layers.transmission.x > 0.0 && (material.layers.dielectric.w >= 1.0 ||
                            (uint(material.layers.diffuse_transmission.w) & 64u) != 0u))))
    {
        return false;
    }
    const float3 origin = mul(float4(world.origin, 1.0), instance.world_to_local).xyz;
    // Do not normalize the transformed direction. The local intersection uses world-ray t.
    const float3 direction = mul(float4(world.direction, 0.0), instance.world_to_local).xyz;
    const RaySegment ray = ray_segment(origin, direction, world.minimum, world.coverage_seed ^ coverage_hash(instance_slot));
    float entry;
    if (!ray_intersects_bounds(ray, blas_nodes[instance.blas_root], candidate.distance, entry))
    {
        return false;
    }

    RayWork stack[ray_stack_size];
    uint pending = 1;
    stack[0] =
    {
        instance.blas_root, entry
    };
    bool hit = false;
    [loop] while (pending != 0u)
    {
        const RayWork work = stack[--pending];
        ray_counter_max(14u, pending + 1u);
        if (work.entry > candidate.distance)
        {
            continue;
        }
        ray_counter_add(6u);
        const RayBvhNode node = blas_nodes[work.node];
        if ((node.right_or_count & ray_leaf_flag) == 0u)
        {
            ray_queue_children(ray, node, blas_nodes, candidate.distance, pending, stack);
            continue;
        }
        const uint end = node.left_or_first +(node.right_or_count & ~ray_leaf_flag);
        [loop] for (uint index = node.left_or_first; index < end; ++index)
        {
            float distance;
            float2 barycentrics;
            bool front_face;
            if (ray_intersects_triangle(ray, ray_triangles[index], material, candidate.distance,
                            shadow_query, optical_boundaries,
                            distance, barycentrics, front_face, visible_range))
            {
                candidate.instance = instance_slot;
                candidate.triangle = index;
                candidate.distance = distance;
                candidate.barycentrics = barycentrics;
                candidate.front_face = front_face;
                hit = true;
            }
        }
    }
    return hit;
}

bool ray_walk_scene(RaySegment world, float maximum, bool optical_boundaries, bool opaque_only, bool skip_null, bool shadow_query,
        float2 visible_range, bool ignore_occluders,
        out RayCandidate candidate)
{
    candidate =
    {};
    candidate.distance = maximum;
    uint count, stride;
    tlas_nodes.GetDimensions(count, stride);
    if (count == 0u || !(world.minimum <= maximum))
    {
        return false;
    }
    float entry;
    if (!ray_intersects_bounds(world, tlas_nodes[0], maximum, entry))
    {
        return false;
    }

    RayWork stack[ray_stack_size];
    uint pending = 1;
    stack[0] =
    {
        0u, entry
    };
    bool hit = false;
    [loop] while (pending != 0u)
    {
        const RayWork work = stack[--pending];
        ray_counter_max(13u, pending + 1u);
        if (work.entry > candidate.distance)
        {
            continue;
        }
        ray_counter_add(5u);
        const RayBvhNode node = tlas_nodes[work.node];
        if ((node.right_or_count & ray_leaf_flag) == 0u)
        {
            ray_queue_children(world, node, tlas_nodes, candidate.distance, pending, stack);
            continue;
        }
        if (ray_walk_mesh(world, node.left_or_first, optical_boundaries, opaque_only, skip_null, shadow_query, visible_range,
                ignore_occluders, candidate))
        {
            hit = true;
        }
    }
    return hit;
}

// Shadow queries from receiver to light reverse the sidedness of single-sided casters.
bool ray_any_hit(float3 origin, float3 direction, float minimum, float maximum, bool shadow_query, uint coverage_seed)
{
    ray_counter_add(1u);
    uint count, stride;
    tlas_nodes.GetDimensions(count, stride);
    if (count == 0u || !(minimum <= maximum))
    {
        return false;
    }

    const RaySegment world = ray_segment(origin, direction, minimum, ray_coverage_seed(origin, direction, coverage_seed));
    RaySegment local = world;
    RayGpuMaterial material =
    {};
    uint tlas_stack[ray_stack_size];
    uint blas_stack[ray_stack_size];
    uint tlas_pending = 1u;
    uint blas_pending = 0u;
    tlas_stack[0] = 0u;
    blas_stack[0] = 0u;
    bool blocked = false;
    // Keep both stacks local to the same loop. Only the current mesh carries material or transform state.
    [loop] while (!blocked &&(tlas_pending != 0u || blas_pending != 0u))
    {
        if (blas_pending != 0u)
        {
            ray_counter_add(6u);
            ray_counter_max(14u, blas_pending);
            const RayBvhNode node = blas_nodes[blas_stack[--blas_pending]];
            float entry;
            if (!ray_intersects_bounds(local, node, maximum, entry))
            {
                continue;
            }
            if ((node.right_or_count & ray_leaf_flag) == 0u)
            {
                blas_stack[blas_pending++] = node.right_or_count;
                blas_stack[blas_pending++] = node.left_or_first;
            }
            else
            {
                const uint end = node.left_or_first +(node.right_or_count & ~ray_leaf_flag);
                [loop] for (uint index = node.left_or_first; index < end && !blocked; ++index)
                {
                    float distance;
                    float2 barycentrics;
                    bool front_face;
                    blocked = ray_intersects_triangle(local, ray_triangles[index], material,
                            maximum, shadow_query, false,
                            distance, barycentrics, front_face);
                }
            }
        }
        else
        {
            ray_counter_add(5u);
            ray_counter_max(13u, tlas_pending);
            const RayBvhNode node = tlas_nodes[tlas_stack[--tlas_pending]];
            float entry;
            if (!ray_intersects_bounds(world, node, maximum, entry))
            {
                continue;
            }
            if ((node.right_or_count & ray_leaf_flag) == 0u)
            {
                tlas_stack[tlas_pending++] = node.right_or_count;
                tlas_stack[tlas_pending++] = node.left_or_first;
            }
            else
            {
                const uint instance_slot = node.left_or_first;
                const RayGpuInstance instance = ray_instances[instance_slot];
                if (shadow_query && instance.casts_shadows == 0u)
                {
                    continue;
                }
                local = ray_segment(mul(float4(origin, 1.0), instance.world_to_local).xyz,
                        mul(float4(direction, 0.0), instance.world_to_local).xyz, minimum,
                        world.coverage_seed ^ coverage_hash(instance_slot));
                material = ray_materials[instance_slot];
                blas_stack[blas_pending++] = instance.blas_root;
            }
        }
    }
    return blocked;
}

public bool ray_occluded(float3 origin, float3 direction, float minimum, float maximum, uint coverage_seed = 0u)
{
    return ray_any_hit(origin, direction, minimum, maximum, false, coverage_seed);
}

public bool ray_shadowed(float3 origin, float3 direction, float minimum, float maximum, uint coverage_seed = 0u)
{
    return ray_any_hit(origin, direction, minimum, maximum, true, coverage_seed);
}

public float3 ray_unpack_normal(uint code, float3 fallback)
{
    if (code == 0x80008000u)
    {
        return fallback;
    }
    const float2 oct = float2(int(code << 16u) >> 16, int(code) >> 16) / 32767.0;
    float3 normal = float3(oct, 1.0 - abs(oct.x) - abs(oct.y));
    const float2 signs = float2(normal.x >= 0.0 ? 1.0 : -1.0, normal.y >= 0.0 ? 1.0 : -1.0);
    normal.xy -= max(0.0, -normal.z) * signs;
    return normalize(normal);
}

public float4 ray_unpack_tangent(uint code)
{
    if ((code & 0x40000000u) == 0u)
    {
        return 0.0;
    }
    const float2 oct = float2(int(code << 17u) >> 17, int(code << 2u) >> 17) / 16383.0;
    float3 tangent = float3(oct, 1.0 - abs(oct.x) - abs(oct.y));
    tangent.xy -= max(0.0, -tangent.z) * float2(tangent.x >= 0.0 ? 1.0 : -1.0,
            tangent.y >= 0.0 ? 1.0 : -1.0);
    return float4(normalize(tangent), (code & 0x80000000u) != 0u ? -1.0 : 1.0);
}

public bool ray_nearest(float3 origin, float3 direction, float minimum, float maximum,
        out RayHit hit,
        bool optical_boundaries = false, uint coverage_seed = 0u, bool opaque_only = false, bool skip_null = false, bool shadow_query = false,
        float2 visible_range = float2(0.0, 3.402823466e38), bool ignore_occluders = false)
{
    ray_counter_add(0u);
    hit =
    {};
    RayCandidate candidate;
    if (!ray_walk_scene(ray_segment(origin, direction, minimum, ray_coverage_seed(origin, direction, coverage_seed)), maximum,
                    optical_boundaries, opaque_only, skip_null, shadow_query, visible_range, ignore_occluders,
                    candidate))
    {
        return false;
    }

    const RayGeometryTriangle triangle = ray_triangles[candidate.triangle];
    const RayGpuInstance instance = ray_instances[candidate.instance];
    float3 local_normal = cross(triangle.b - triangle.a, triangle.c - triangle.a);
    hit.front_face = candidate.front_face;
    if (optical_boundaries && ray_materials[candidate.instance].emissive_sided.y == 2u &&
            dot(local_normal, ray_unpack_normal(triangle.normal_a, local_normal)) < 0.0)
    {
        // Procedural side triangles and caps can have different winding. Use the authored outward normal.
        local_normal = -local_normal;
        hit.front_face = !hit.front_face;
    }
    const float3 world_normal = mul((float3x3) instance.world_to_local, local_normal);
    hit.position = origin + direction * candidate.distance;
    hit.previous_local_position = triangle.previous_a + candidate.barycentrics.x * (triangle.previous_b - triangle.previous_a) +
            candidate.barycentrics.y * (triangle.previous_c - triangle.previous_a);
    hit.geometric_normal = normalize(world_normal);
    hit.uv0 = ray_interpolate_uv(triangle.uv0_a, triangle.uv0_b, triangle.uv0_c,
            candidate.barycentrics);
    hit.uv1 = ray_interpolate_uv(triangle.uv1_a, triangle.uv1_b, triangle.uv1_c,
            candidate.barycentrics);
    hit.vertex_color = ray_vertex_color(triangle, candidate.barycentrics);
    hit.barycentrics = candidate.barycentrics;
    hit.distance = candidate.distance;
    hit.instance = candidate.instance;
    hit.triangle = candidate.triangle;
    hit.source_triangle = triangle.source_triangle;
    return true;
}
