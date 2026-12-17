module ray_query;

import materials.material_sampling;
import materials.material_layers;
import diagnostics.ray_counters;

public struct RayBvhNode
{
    public float3 minimum;
    public uint left_or_first;
    public float3 maximum;
    public uint right_or_count;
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
    public uint geometry_layout; // GPU upload of RayGpuInstance.deformed. Zero uses interleaved triangles.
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
StructuredBuffer<RayGeometryTriangle> ray_triangles : register(t3);
StructuredBuffer<RayBvhNode> blas_nodes : register(t117);
public StructuredBuffer<RayGpuInstance> ray_instances : register(t118);
public StructuredBuffer<RayGpuMaterial> ray_materials : register(t119);

// Keep the first 48 bytes of each split triangle contiguous for opaque traversal.
// The remaining 148 bytes are only needed for alpha coverage or surface evaluation.
public struct RayTriangleVertices
{
    public float3 a;
    public uint source_triangle;
    public float3 b;
    public uint normal_a;
    public float3 c;
    public uint normal_b;
};

#if defined(TAJS_EXTENDED_MATERIAL_BINDINGS) || defined(TAJS_DIRECT_MATERIAL_BINDINGS)
#define TAJS_SPLIT_RAY_GEOMETRY 1
static const uint ray_split_pose = 1u;
static const uint ray_split_primary = 2u;
struct RayTriangleAttributes
{
    float2 uv0_a, uv0_b, uv0_c;
    float2 uv1_a, uv1_b, uv1_c;
    uint normal_c;
    float4 color_a, color_b, color_c;
    float3 previous_a, previous_b, previous_c;
    uint tangent_a, tangent_b, tangent_c;
};
StructuredBuffer<RayTriangleVertices> deformed_vertices : register(t147);
StructuredBuffer<RayTriangleAttributes> deformed_attributes : register(t148);
StructuredBuffer<RayBvhNode> deformed_nodes : register(t149);
StructuredBuffer<RayTriangleVertices> primary_vertices : register(t150);
StructuredBuffer<RayTriangleAttributes> primary_attributes : register(t151);

RayGeometryTriangle ray_join_triangle(RayTriangleVertices v, RayTriangleAttributes a)
{
    return {v.a, v.source_triangle, v.b, v.normal_a, v.c, v.normal_b,
            a.uv0_a, a.uv0_b, a.uv0_c, a.uv1_a, a.uv1_b, a.uv1_c, a.normal_c,
            a.color_a, a.color_b, a.color_c, a.previous_a, a.previous_b, a.previous_c,
            a.tangent_a, a.tangent_b, a.tangent_c};
}
#endif

public RayBvhNode ray_blas_node(uint index, uint geometry_layout)
{
#ifdef TAJS_SPLIT_RAY_GEOMETRY
    if (geometry_layout == ray_split_pose)
    {
        return deformed_nodes[index];
    }
#endif
    return blas_nodes[index];
}

public RayTriangleVertices ray_vertices(uint index, uint geometry_layout)
{
#ifdef TAJS_SPLIT_RAY_GEOMETRY
    if (geometry_layout == ray_split_pose)
    {
        return deformed_vertices[index];
    }
    if (geometry_layout == ray_split_primary)
    {
        return primary_vertices[index];
    }
#endif
    const RayGeometryTriangle t = ray_triangles[index];
    return {t.a, t.source_triangle, t.b, t.normal_a, t.c, t.normal_b};
}

RayGeometryTriangle ray_triangle(uint index, uint geometry_layout)
{
#ifdef TAJS_SPLIT_RAY_GEOMETRY
    if (geometry_layout == ray_split_pose)
    {
        return ray_join_triangle(deformed_vertices[index], deformed_attributes[index]);
    }
    if (geometry_layout == ray_split_primary)
    {
        return ray_join_triangle(primary_vertices[index], primary_attributes[index]);
    }
#endif
    return ray_triangles[index];
}

static const uint ray_leaf_flag = 0x80000000u;
// GPU-only layouts tag the left word of internal mesh roots (ray_layout.cpp).
static const uint ray_alternate_root = 0x80000000u;
// Compact8 visit order belongs to the instance, independent of atlas storage.
static const uint ray_near_first = 0x80000000u;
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

public RayGeometryTriangle ray_triangle(RayHit hit)
{
    return ray_triangle(hit.triangle, ray_instances[hit.instance].geometry_layout);
}

public struct RaySegment
{
    public float3 origin;
    public float3 direction;
    public float3 inverse_direction;
    public float minimum;
    public uint coverage_seed;
};

public struct RayWork
{
    public uint node;
    public float entry;
};

struct RayCandidate
{
    uint instance;
    uint triangle;
    float distance;
    float2 barycentrics;
    bool front_face;
};

public RaySegment ray_segment(float3 origin, float3 direction, float minimum, uint coverage_seed = 0u)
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

// Mix the instance before the triangle. XORing both hashed indices into
// the same seed cancels equal indices and aliases swapped pairs of layers.
uint instance_coverage_seed(RaySegment world, uint instance_slot)
{
    return coverage_hash(world.coverage_seed ^ coverage_hash(instance_slot + 0x9e3779b9u));
}

// The reciprocal slab test and the triangle predicate round independently.
// Keep their broad phase conservative at shared edges and finite endpoints.
// Only the exact triangle test decides whether t is inside the ray segment.
static const float barycentric_tolerance = 1.0e-6;
static const float slab_margin = 2.0 * barycentric_tolerance;

public bool4 ray_parallel_outside(float4 lo, float4 hi, float origin)
{
    const float4 margin = (hi - lo) * slab_margin;
    return (lo - margin > origin) | (hi + margin < origin);
}

public bool4 ray_overlaps_slabs(float4 entry, float4 end)
{
    return entry - abs(entry) * slab_margin <= end + abs(end) * slab_margin;
}

public bool ray_intersects_bounds(RaySegment ray, RayBvhNode node, float maximum, out float entry)
{
    ray_counter_add(2u);
    entry = ray.minimum;
    [unroll] for (uint axis = 0; axis < 3; ++axis)
    {
        const float origin = ray.origin[axis];
        if (ray.direction[axis] == 0.0)
        {
            const float margin = (node.maximum[axis] - node.minimum[axis]) * slab_margin;
            if (origin < node.minimum[axis] - margin || origin > node.maximum[axis] + margin)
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
    // The queued entry must also be conservative when an earlier hit shortens the ray.
    entry = max(ray.minimum, entry - abs(entry) * slab_margin);
    return entry <= maximum + abs(maximum) * slab_margin;
}

public void ray_queue_children(RaySegment ray, RayBvhNode parent, RayBvhNode left_node, RayBvhNode right_node,
        float maximum,
        inout uint pending, inout RayWork stack[ray_stack_size])
{
    const uint left = parent.left_or_first;
    const uint right = parent.right_or_count;
    float left_entry, right_entry;
    const bool hits_left = ray_intersects_bounds(ray, left_node, maximum, left_entry);
    const bool hits_right = ray_intersects_bounds(ray, right_node, maximum, right_entry);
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

public bool ray_triangle_geometry(RaySegment ray, RayTriangleVertices vertices, float maximum,
        bool cull_single_sided, bool reverse_sidedness,
        out float distance, out float2 barycentrics, out bool front_face)
{
    distance = 0.0;
    barycentrics = 0.0;
    const float3 edge_ab = vertices.b - vertices.a;
    const float3 edge_ac = vertices.c - vertices.a;
    const float3 perpendicular = cross(ray.direction, edge_ac);
    const float determinant = dot(edge_ab, perpendicular);
    // The ray is in mesh space. The determinant already excludes the instance's mirror.
    front_face = determinant > 0.0;
    if (determinant == 0.0 || !isfinite(determinant) || (cull_single_sided && front_face == reverse_sidedness))
    {
        return false;
    }
    const float3 relative_origin = ray.origin - vertices.a;
    const float3 origin_cross = cross(relative_origin, edge_ab);
    const float inverse_determinant = rcp(determinant);
    const float u = dot(relative_origin, perpendicular) * inverse_determinant;
    const float v = dot(ray.direction, origin_cross) * inverse_determinant;
    const float t = dot(edge_ac, origin_cross) * inverse_determinant;
    if (!(u >= -barycentric_tolerance && v >= -barycentric_tolerance &&
            u + v <= 1.0 + barycentric_tolerance && t >= ray.minimum && t <= maximum))
    {
        return false;
    }
    distance = t;
    barycentrics = float2(u, v);
    return true;
}

bool ray_intersects_triangle(RaySegment ray, uint index, uint geometry_layout, RayGpuMaterial material,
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
    const bool volume_boundary = optical_boundaries && (material_has_explicit_boundary(material.layers) || (!material_is_unlit(material.layers) &&
            !ray_material_is_constant_metal(material) && material.layers.transmission.y > 0.0 &&
            (material.layers.transmission.x > 0.0 || material.layers.attenuation.w > 0.0)));
    float t;
    if (!ray_triangle_geometry(ray, ray_vertices(index, geometry_layout), maximum, material.emissive_sided.y == 0u && !volume_boundary,
            reverse_sidedness, t, barycentrics, front_face))
    {
        return false;
    }
    if ((t < visible_range.x || t > visible_range.y) && !material_has_explicit_boundary(material.layers))
    {
        return false;
    }
    const float cutoff = material.emission_cutoff.w;
    const bool blended = material_is_blended(material.layers);
    if (cutoff > 0.0 || blended)
    {
        const RayGeometryTriangle triangle = ray_triangle(index, geometry_layout);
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

bool ray_visit_leaf(RaySegment ray, RayBvhNode node, uint instance_slot, uint geometry_layout, RayGpuMaterial material,
        bool shadow_query, bool optical_boundaries, float2 visible_range, bool any_hit, inout RayCandidate candidate)
{
    bool hit = false;
    const uint end = node.left_or_first + (node.right_or_count & ~ray_leaf_flag);
    [loop] for (uint index = node.left_or_first; index < end; ++index)
    {
        float distance;
        float2 barycentrics;
        bool front_face;
        if (ray_intersects_triangle(ray, index, geometry_layout, material, candidate.distance, shadow_query, optical_boundaries,
                distance, barycentrics, front_face, visible_range))
        {
            if (any_hit)
            {
                return true;
            }
            // Coincident accepted hits must not depend on tree or leaf order.
            // Read source IDs only for a tie within the same mesh placement.
            if (distance == candidate.distance)
            {
                if (instance_slot > candidate.instance)
                {
                    continue;
                }
                [branch] if (instance_slot == candidate.instance)
                {
                    const uint previous = ray_vertices(candidate.triangle, geometry_layout).source_triangle;
                    if (ray_vertices(index, geometry_layout).source_triangle >= previous)
                    {
                        continue;
                    }
                }
            }
            candidate.instance = instance_slot;
            candidate.triangle = index;
            candidate.distance = distance;
            candidate.barycentrics = barycentrics;
            candidate.front_face = front_face;
            hit = true;
        }
    }
    return hit;
}

// CompressedGroup in ray_layout.cpp. Two slots contain the group origin,
// exponents and six byte planes. A separate slot holds the child references.
struct RayCompressedBounds
{
    float3 origin;
    float3 scale;
    uint count;
    uint3 low0, low1, high0, high1;
};

RayCompressedBounds ray_compressed_bounds(uint base, uint geometry_layout)
{
    const RayBvhNode a = ray_blas_node(base, geometry_layout);
    const RayBvhNode b = ray_blas_node(base + 1u, geometry_layout);
    const uint header = a.left_or_first;
    RayCompressedBounds bounds;
    bounds.origin = a.minimum;
    bounds.scale = asfloat((uint3(header, header >> 8u, header >> 16u) & 255u) << 23u);
    bounds.count = header >> 24u;
    bounds.low0 = asuint(float3(a.maximum.x, b.minimum.x, b.maximum.x));
    bounds.low1 = asuint(float3(a.maximum.y, b.minimum.y, b.maximum.y));
    bounds.high0 = asuint(float3(a.maximum.z, b.minimum.z, b.maximum.z));
    bounds.high1 = uint3(a.right_or_count, b.left_or_first, b.right_or_count);
    return bounds;
}

uint4 ray_bytes(uint word)
{
    return (word >> uint4(0u, 8u, 16u, 24u)) & 255u;
}

// Each component covers one child. Compare in the same precision and
// coordinate system as the enclosing scalar boxes to preserve slab ties.
bool4 ray_packet_slabs(RaySegment ray, RayCompressedBounds box, uint3 lower, uint3 upper,
        float maximum, out float4 entry)
{
    entry = ray.minimum;
    float4 exit_t = maximum;
    [unroll] for (uint axis = 0u; axis < 3u; ++axis)
    {
        const bool reverse_axis = ray.direction[axis] < 0.0;
        precise float4 lo = box.origin[axis] + float4(ray_bytes(reverse_axis ? upper[axis] : lower[axis])) * box.scale[axis];
        precise float4 hi = box.origin[axis] + float4(ray_bytes(reverse_axis ? lower[axis] : upper[axis])) * box.scale[axis];
        const float origin = ray.origin[axis];
        if (ray.direction[axis] == 0.0)
        {
            exit_t = select(ray_parallel_outside(lo, hi, origin), -3.402823466e38, exit_t);
        }
        else
        {
            const float4 low = lo - origin;
            const float4 high = hi - origin;
            const float4 a = select(low == 0.0, 0.0, low * ray.inverse_direction[axis]);
            const float4 b = select(high == 0.0, 0.0, high * ray.inverse_direction[axis]);
            entry = max(entry, a);
            exit_t = min(exit_t, b);
        }
    }
    return ray_overlaps_slabs(entry, exit_t);
}

uint ray_packet(RaySegment ray, RayCompressedBounds box, uint3 lower, uint3 upper,
        float maximum, uint start, uint order)
{
    float4 entry;
    const uint4 slot = start + uint4(0u, 1u, 2u, 3u);
    const bool4 accepted = ray_packet_slabs(ray, box, lower, upper, maximum, entry) & (slot < box.count);
    const uint4 masks = select(accepted, 1u << (slot ^ order), 0u);
    return masks.x | masks.y | masks.z | masks.w;
}

public uint ray_compressed_mask(RaySegment ray, uint base, uint geometry_layout, float maximum, uint order)
{
    const RayCompressedBounds bounds = ray_compressed_bounds(base, geometry_layout);
    ray_counter_add(2u, bounds.count);
    uint mask = ray_packet(ray, bounds, bounds.low0, bounds.high0, maximum, 0u, order);
    mask |= ray_packet(ray, bounds, bounds.low1, bounds.high1, maximum, 4u, order);
    return mask;
}

public RayBvhNode ray_compressed_child(uint base, uint slot, uint geometry_layout)
{
    const RayBvhNode refs = ray_blas_node(base + 2u, geometry_layout);
    const uint4 half_group = slot < 4u ? uint4(asuint(refs.minimum), refs.left_or_first) :
            uint4(asuint(refs.maximum), refs.right_or_count);
    const uint child = half_group[slot & 3u];
    RayBvhNode node = {};
    if ((child & ray_leaf_flag) != 0u)
    {
        node.left_or_first = child & 0x1fffffffu;
        node.right_or_count = ray_leaf_flag | (1u + ((child >> 29u) & 3u));
    }
    else
    {
        node.left_or_first = child;
    }
    return node;
}

// Compact8 addresses are absolute 16-byte blocks. Two successive 80-byte
// groups share one 32-byte buffer element without sharing any data.
uint4 ray_compact_block(uint address, uint geometry_layout)
{
    const RayBvhNode node = ray_blas_node(address >> 1u, geometry_layout);
    return (address & 1u) == 0u ? uint4(asuint(node.minimum), node.left_or_first)
                                : uint4(asuint(node.maximum), node.right_or_count);
}

// Metadata stores a bit position and a unary span. The low 24 bits of
// the result name triangles, the upper eight name inner children.
uint ray_compact_packet(RaySegment ray, RayCompressedBounds box, uint3 lower, uint3 upper,
        float maximum, uint metadata, uint order, bool near_first, uint allowed, uint start,
        inout float nearest, inout uint selected)
{
    float4 entry;
    const uint4 meta = ray_bytes(metadata);
    ray_counter_add(2u, dot(select(meta != 0u, 1u, 0u), uint4(1u)));
    const bool4 accepted = ray_packet_slabs(ray, box, lower, upper, maximum, entry) & (meta != 0u);
    if (near_first)
    {
        const uint4 bits = uint4(1u, 2u, 4u, 8u) << start;
        const uint4 live = select(accepted, bits & allowed, 0u);
        const float4 distances = select(live != 0u, entry, 3.402823466e38);
        const float first = min(min(distances.x, distances.y), min(distances.z, distances.w));
        const uint4 ties = select(distances == first, live, 0u);
        const uint tied = ties.x | ties.y | ties.z | ties.w;
        if (tied != 0u && (selected == 8u || first < nearest))
        {
            nearest = first;
            selected = uint(firstbitlow(tied));
        }
        return live.x | live.y | live.z | live.w;
    }
    const uint4 lane = meta & 31u;
    const uint4 mask = select(accepted, (meta >> 5u) << select(lane >= 24u, lane ^ order, lane), 0u);
    return mask.x | mask.y | mask.z | mask.w;
}

bool ray_walk_compact(RaySegment ray, uint root_index, RayBvhNode root, uint instance_slot, uint geometry_layout,
        RayGpuMaterial material, bool shadow_query, bool optical_boundaries, float2 visible_range, bool any_hit,
        inout RayCandidate candidate)
{
    const bool near_first = (root_index & ray_near_first) != 0u;
    const uint order = 7u ^ ((uint(ray.direction.x < 0) << 2u) | (uint(ray.direction.y < 0) << 1u) | uint(ray.direction.z < 0));
    // The encoder bounds the tree depth. Each level saves at most one
    // sibling set, even when all eight children overlap.
    uint2 stack[ray_stack_size];
    stack[0] = 0u;
    uint pending = 0u;
    bool hit = false;
    uint address = root.left_or_first & ~ray_alternate_root;
    uint allowed = 255u;
    [loop] for (;;)
    {
        const uint4 header = ray_compact_block(address, geometry_layout);
        const uint4 links = ray_compact_block(address + 1u, geometry_layout);
        const uint4 a = ray_compact_block(address + 2u, geometry_layout);
        const uint4 b = ray_compact_block(address + 3u, geometry_layout);
        const uint4 c = ray_compact_block(address + 4u, geometry_layout);
        const uint inner = header.w >> 24u;
        RayCompressedBounds box = {};
        box.origin = asfloat(header.xyz);
        box.scale = asfloat(ray_bytes(header.w).xyz << 23u);
        float nearest = candidate.distance;
        uint selected = 8u;
        uint mask = ray_compact_packet(ray, box, uint3(a.x, a.z, b.x), uint3(b.z, c.x, c.z),
                candidate.distance, links.z, order, near_first, allowed, 0u, nearest, selected);
        mask |= ray_compact_packet(ray, box, uint3(a.y, a.w, b.y), uint3(b.w, c.y, c.w),
                candidate.distance, links.w, order, near_first, allowed, 4u, nearest, selected);
        if (near_first && mask != 0u)
        {
            // Re-test unvisited siblings on return with the shortened ray.
            mask &= ~(1u << selected);
            if (mask != 0u)
            {
                stack[pending++] = uint2(address, mask);
                ray_counter_max(14u, pending);
            }
            const uint meta = ((selected < 4u ? links.z : links.w) >> (8u * (selected & 3u))) & 255u;
            mask = (meta >> 5u) << (meta & 31u);
        }
        uint leaves = mask & 0x00ffffffu;
        [loop] while (leaves != 0u)
        {
            const uint index = uint(firstbithigh(leaves));
            leaves &= ~(1u << index);
            RayBvhNode leaf = {};
            leaf.left_or_first = links.y + index;
            leaf.right_or_count = ray_leaf_flag | 1u;
            if (ray_visit_leaf(ray, leaf, instance_slot, geometry_layout, material, shadow_query, optical_boundaries,
                    visible_range, any_hit, candidate))
            {
                if (any_hit) return true;
                hit = true;
            }
        }
        // Octant mode saves a child base with ordered hits in the upper
        // byte and the original inner-slot mask for compact addressing.
        uint2 work = uint2(links.x, (mask & 0xff000000u) | inner);
        if (work.y < 0x01000000u)
        {
            if (pending == 0u) return hit;
            work = stack[--pending];
            if (near_first)
            {
                address = work.x;
                allowed = work.y;
                continue;
            }
        }
        const uint bit = uint(firstbithigh(work.y));
        const uint slot = (bit - 24u) ^ (near_first ? 0u : order);
        address = work.x + 5u * countbits(work.y & ((1u << slot) - 1u));
        ray_counter_add(6u);
        allowed = 255u;
        work.y &= ~(1u << bit);
        if (work.y >= 0x01000000u)
        {
            stack[pending++] = work;
            ray_counter_max(14u, pending);
        }
    }
}

// The caller has already accepted the internal root's bounds. A zero child
// count selects threaded preorder. Wide layouts use a sibling mask per level.
bool ray_walk_alternate(RaySegment ray, uint root_index, RayBvhNode root, uint instance_slot, uint geometry_layout,
        RayGpuMaterial material, bool shadow_query, bool optical_boundaries, float2 visible_range, bool any_hit,
        inout RayCandidate candidate)
{
#if defined(TAJS_COMPACT8_PATH)
    return ray_walk_compact(ray, root_index, root, instance_slot, geometry_layout, material, shadow_query,
            optical_boundaries, visible_range, any_hit, candidate);
#else
#if defined(TAJS_COMPRESSED8_PATH)
    // Binary fallback roots bypass this dispatcher.
    const bool stackless = false;
    const bool compressed = true;
#else
    if (root.right_or_count == 80u)
        return ray_walk_compact(ray, root_index, root, instance_slot, geometry_layout, material, shadow_query,
                optical_boundaries, visible_range, any_hit, candidate);
    const bool stackless = root.right_or_count == 0u;
    const bool compressed = root.right_or_count == 8u;
#endif
    const uint order = (uint(ray.direction.x < 0) << 2u) | (uint(ray.direction.y < 0) << 1u) | uint(ray.direction.z < 0);
    const uint first_or_end = root.left_or_first & ~ray_alternate_root;
    uint cursor = (root_index & ~ray_near_first) + 1u;
    // At least two binary levels per descent, one pending mask per level. At depth
    // 31 the final group contains only leaves, so 16 slots cover all paths.
    uint2 groups[ray_stack_size / 2];
    groups[0] = uint2(0u, 0u);
    uint pending = 0u;
    RayBvhNode node = root;
    node.left_or_first = first_or_end;
    bool hit = false;
    [loop] for (;;)
    {
        if (stackless)
        {
            if (cursor >= first_or_end)
            {
                break;
            }
            node = ray_blas_node(cursor++, geometry_layout);
            ray_counter_add(6u);
            float entry;
            if (!ray_intersects_bounds(ray, node, candidate.distance, entry))
            {
                if ((node.right_or_count & ray_leaf_flag) == 0u)
                {
                    cursor = node.left_or_first;
                }
                continue;
            }
        }
        else
        {
            uint2 group = uint2(node.left_or_first, 0u);
            uint slot = 0u;
            if ((node.right_or_count & ray_leaf_flag) == 0u)
            {
                if (compressed)
                {
                    group.y = ray_compressed_mask(ray, group.x, geometry_layout, candidate.distance, order);
                }
                else
                {
                    float nearest = candidate.distance;
                    [loop] for (uint i = 0u; i < node.right_or_count; ++i)
                    {
                        const RayBvhNode child = ray_blas_node(group.x + i, geometry_layout);
                        float entry;
                        if (ray_intersects_bounds(ray, child, candidate.distance, entry))
                        {
                            if (group.y == 0u || entry < nearest)
                            {
                                nearest = entry;
                                slot = i;
                            }
                            group.y |= 1u << i;
                        }
                    }
                }
            }
            // Compressed masks are already in ray-octant order. Wide4
            // still chooses its nearest child on the initial descent.
            if (group.y == 0u)
            {
                if (pending == 0u)
                {
                    break;
                }
                group = groups[--pending];
                slot = uint(firstbitlow(group.y));
            }
            else if (compressed)
            {
                slot = uint(firstbitlow(group.y));
            }
            group.y &= ~(1u << slot);
            if (group.y != 0u)
            {
                groups[pending++] = group;
                ray_counter_max(14u, pending);
            }
            if (compressed)
            {
                node = ray_compressed_child(group.x, slot ^ order, geometry_layout);
            }
            else
            {
                node = ray_blas_node(group.x + slot, geometry_layout);
            }
            ray_counter_add(6u);
        }
        if ((node.right_or_count & ray_leaf_flag) == 0u)
        {
            continue;
        }
        if (ray_visit_leaf(ray, node, instance_slot, geometry_layout, material, shadow_query, optical_boundaries,
                visible_range, any_hit, candidate))
        {
            if (any_hit)
            {
                return true;
            }
            hit = true;
        }
    }
    return hit;
#endif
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
    const RaySegment ray = ray_segment(origin, direction, world.minimum, instance_coverage_seed(world, instance_slot));
    float entry;
    const uint geometry_layout = instance.geometry_layout;
    const RayBvhNode root = ray_blas_node(instance.blas_root & ~ray_near_first, geometry_layout);
    if (!ray_intersects_bounds(ray, root, candidate.distance, entry))
    {
        return false;
    }
    if ((root.left_or_first & ray_alternate_root) != 0u)
    {
        ray_counter_add(6u);
        return ray_walk_alternate(ray, instance.blas_root, root, instance_slot, geometry_layout, material, shadow_query,
                optical_boundaries, visible_range, false, candidate);
    }

    RayWork stack[ray_stack_size];
    uint pending = 1;
    stack[0] =
    {
        instance.blas_root & ~ray_near_first, entry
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
        const RayBvhNode node = ray_blas_node(work.node, geometry_layout);
        if ((node.right_or_count & ray_leaf_flag) == 0u)
        {
            ray_queue_children(ray, node, ray_blas_node(node.left_or_first, geometry_layout), ray_blas_node(node.right_or_count, geometry_layout),
                    candidate.distance, pending, stack);
            continue;
        }
        if (ray_visit_leaf(ray, node, instance_slot, geometry_layout, material, shadow_query, optical_boundaries,
                visible_range, false, candidate))
        {
            hit = true;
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
    // Let the first hit win even at the inclusive upper segment endpoint.
    candidate.instance = 0xffffffffu;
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
            ray_queue_children(world, node, tlas_nodes[node.left_or_first], tlas_nodes[node.right_or_count],
                    candidate.distance, pending, stack);
            continue;
        }
        if (ray_walk_mesh(world, node.left_or_first, optical_boundaries, opaque_only, skip_null, shadow_query, visible_range,
                ignore_occluders, candidate))
        {
            // Keep the triangle loop specialized for ordered hits. Once a
            // deterministic opaque placement blocks the straight connection,
            // skip the rest of the scene. Blended coverage needs segment order.
            if (shadow_query && !ray_material_has_connection_boundary(ray_materials[candidate.instance].layers) &&
                    !material_is_blended(ray_materials[candidate.instance].layers))
                return true;
            hit = true;
        }
    }
    return hit;
}

// Shadow queries from receiver to light reverse the sidedness of single-sided casters.
bool ray_any_hit(float3 origin, float3 direction, float minimum, float maximum, bool shadow_query, uint coverage_seed,
        out uint witness)
{
    witness = 0xffffffffu;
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
    uint geometry_layout = 0u;
    // Keep both stacks local to the same loop. Only the current mesh carries material or transform state.
    [loop] while (!blocked &&(tlas_pending != 0u || blas_pending != 0u))
    {
        if (blas_pending != 0u)
        {
            ray_counter_add(6u);
            ray_counter_max(14u, blas_pending);
            const uint node_index = blas_stack[--blas_pending];
            const RayBvhNode node = ray_blas_node(node_index & ~ray_near_first, geometry_layout);
            float entry;
            if (!ray_intersects_bounds(local, node, maximum, entry))
            {
                continue;
            }
            if ((node.right_or_count & ray_leaf_flag) == 0u)
            {
                if ((node.left_or_first & ray_alternate_root) != 0u)
                {
                    RayCandidate candidate = {};
                    candidate.distance = maximum;
                    blocked = ray_walk_alternate(local, node_index, node, 0u, geometry_layout, material, shadow_query,
                            false, float2(0.0, 3.402823466e38), true, candidate);
                    continue;
                }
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
                    blocked = ray_intersects_triangle(local, index, geometry_layout, material,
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
                        instance_coverage_seed(world, instance_slot));
                // The current BLAS drains before another instance is selected.
                // This is an accepted blocker on success, without a nearest-hit claim.
                witness = instance_slot;
                material = ray_materials[instance_slot];
                geometry_layout = instance.geometry_layout;
                blas_stack[blas_pending++] = instance.blas_root;
            }
        }
    }
    return blocked;
}

public bool ray_occluded(float3 origin, float3 direction, float minimum, float maximum, uint coverage_seed = 0u)
{
    uint ignored;
    return ray_any_hit(origin, direction, minimum, maximum, false, coverage_seed, ignored);
}

public float ray_hit_bias(RayHit hit, float3 normal, float3 incoming)
{
    // Stand clear of FP32 position and ray reconstruction error without tying transport
    // to the editor camera's near plane or a global world-space shadow bias.
    const float position_scale = dot(abs(hit.position), abs(normal));
    const float travel_scale = hit.distance * abs(dot(incoming, normal));
    return max(1.0e-7,(position_scale + travel_scale) * 4.76837158e-7);
}

// The caller chooses a precision budget for this hit. Offset to the
// outgoing side and stop short of finite emitters by the same budget.
public float3 shadow_ray_origin(float3 world, float3 geometric, float3 direction, float bias)
{
    const float side = dot(geometric, direction) < 0.0 ? -1.0 : 1.0;
    return world + (side * geometric + direction) * bias;
}

public float shadow_ray_maximum(float distance, float bias)
{
    return max(0.0, distance - 2.0 * bias);
}

public bool ray_shadowed(float3 origin, float3 direction, float minimum, float maximum, uint coverage_seed = 0u)
{
    uint ignored;
    return ray_any_hit(origin, direction, minimum, maximum, true, coverage_seed, ignored);
}

public bool ray_shadow_witness(float3 origin, float3 direction, float maximum, out uint witness)
{
    return ray_any_hit(origin, direction, 0.0, maximum, true, 0u, witness);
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

// A connection returns only the instance for opaque blockers. All
// boundary hits and ordinary nearest queries reconstruct the full hit.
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

    if (shadow_query && !ray_material_has_connection_boundary(ray_materials[candidate.instance].layers))
    {
        hit.instance = candidate.instance;
        return true;
    }
    const RayGpuInstance instance = ray_instances[candidate.instance];
    const RayGeometryTriangle triangle = ray_triangle(candidate.triangle, instance.geometry_layout);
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
