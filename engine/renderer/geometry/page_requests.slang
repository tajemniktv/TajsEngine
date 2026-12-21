// PageCandidate, PageRange and MeshPageRequest in page_feedback.h. Only the hierarchy
// bounds and error are required, even when the children have no mapping.
struct Candidate
{
    float3 minimum;
    float3 maximum;
};

struct PageRange
{
    uint first;
    uint count;
    uint source;
    uint group;
    float refineBelowW;
    uint resident;
};

cbuffer Camera : register(b0)
{
    float4 planes[6];
    float4 forward;
    float nearPlane;
    uint perspective;
    uint count;
    uint dispatchColumns;
};
StructuredBuffer<Candidate> candidates : register(t0);
StructuredBuffer<PageRange> ranges : register(t1);
RWStructuredBuffer<uint4> requests : register(u0);

float nearest(Candidate page, float3 axis)
{
    float3 corner = float3(axis.x >= 0 ? page.minimum.x : page.maximum.x,
                           axis.y >= 0 ? page.minimum.y : page.maximum.y,
                           axis.z >= 0 ? page.minimum.z : page.maximum.z);
    return dot(axis, corner);
}

float priority(Candidate page, PageRange range)
{
    [unroll]
    for (uint i = 0; i < 6; ++i)
    {
        float4 plane = planes[i];
        float distance = plane.w - nearest(page, -plane.xyz);
        float tolerance = 1e-6 * (abs(plane.w) + dot(abs(plane.xyz), max(abs(page.minimum), abs(page.maximum))));
        if (distance < -tolerance)
            return 0;
    }
    float z = nearest(page, forward.xyz) + forward.w;
    float error = z <= nearPlane ? 3.402823e38 : range.refineBelowW / (perspective != 0u ? z : 1.0);
    // The leaf subtree is level zero. Keep funded detail in the hysteresis
    // band so admission can compare a new request with its real competitors.
    return error > (range.resident != 0u ? 0.85 : 1.0) ? min(error, 3.402823e38) : 0;
}

groupshared float votes[64];

[numthreads(64, 1, 1)]
void RequestMeshPages(uint3 group : SV_GroupID, uint lane : SV_GroupIndex)
{
    uint slot = group.x + group.y * dispatchColumns;
    if (slot >= count)
        return;
    PageRange range = ranges[slot];
    float best = 0;
    for (uint i = lane; i < range.count; i += 64)
        best = max(best, priority(candidates[range.first + i], range));
    if (range.count > 1)
    {
        votes[lane] = best;
        [unroll]
        for (uint width = 32; width > 0; width >>= 1)
        {
            GroupMemoryBarrierWithGroupSync();
            if (lane < width)
                votes[lane] = max(votes[lane], votes[lane + width]);
        }
        if (lane == 0)
            best = votes[0];
    }
    if (lane == 0)
    {
        requests[slot] = uint4(range.source, range.group, best > 0 ? 0u : 1u, asuint(best));
    }
}
