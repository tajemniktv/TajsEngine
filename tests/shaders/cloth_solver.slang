// One group per 2 m square panel. The root UAV advances by one eight-panel
// frame each tick, retaining every state for comparison after the batch.
struct Particle
{
    float3 position;
    float wind;
    float3 velocity;
    float padding;
};

RWStructuredBuffer<Particle> history : register(u0);
groupshared float3 positions[81];

// Each parity selects disjoint pairs, so both endpoints can be updated
// without atomics. Edges starting at the seam have only one mobile end.
void project_edge(uint a, uint b)
{
    float3 delta = positions[b] - positions[a];
    float3 correction = delta * (1.0 - 0.25 / max(length(delta), 1e-8));
    if (a >= 9)
    {
        correction *= 0.5;
        positions[a] += correction;
    }
    positions[b] -= correction;
}

[shader("compute")]
[numthreads(9, 9, 1)]
void ClothSolver(uint3 panel : SV_GroupID, uint3 lane : SV_GroupThreadID)
{
    uint i = lane.y * 9 + lane.x;
    uint index = panel.x * 81 + i;
    Particle p = history[index];
    const float dt = 0.02 / 8.0;
    [loop]
    for (uint step = 0; step < 8; ++step)
    {
        if (lane.y > 0)
        {
            p.velocity = p.velocity * (1.0 - dt) + float3(0, -9.81, p.wind) * dt;
        }
        positions[i] = p.position + p.velocity * dt;
        GroupMemoryBarrierWithGroupSync();
        [unroll]
        for (uint parity = 0; parity < 2; ++parity)
        {
            if (lane.y < 8 && (lane.y & 1) == parity)
            {
                project_edge(i, i + 9);
            }
            GroupMemoryBarrierWithGroupSync();
            if (lane.y > 0 && lane.x < 8 && (lane.x & 1) == parity)
            {
                project_edge(i, i + 1);
            }
            GroupMemoryBarrierWithGroupSync();
        }
        p.velocity = (positions[i] - p.position) / dt;
        p.position = positions[i];
    }
    history[index + 8 * 81] = p;
}
