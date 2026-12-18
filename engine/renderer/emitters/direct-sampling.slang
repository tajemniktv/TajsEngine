module direct_sampling;

import emitters.lights;
import diagnostics.ray_counters;
import transport.sample_sequence;

#ifndef TAJS_ALL_HIT_LIGHTS
#define TAJS_ALL_HIT_LIGHTS 0
#endif

// All receivers consume the same unoccluded incident sample. The receiver
// owns visibility, directional response and any medium on the connection.
public struct AnalyticLightSample
{
    public uint row;
    public AnalyticLight light;
    public float3 direction;
    public float3 incident;
    public float distance;
};

bool sample_light_row(float3 position, uint row, out AnalyticLightSample candidate)
{
    candidate.row = row;
    candidate.light = scene_lights[row];
    return analytic_light_incident(candidate.light, position, candidate.direction, candidate.incident, candidate.distance);
}

public struct DirectLightSampler
{
    public LightIterator rows;
    public float scale;
    public bool resampled;
};

public DirectLightSampler direct_light_sampler(float3 position)
{
    return {light_iterator(position), 1.0, false};
}

// Receiver tiles encode at most fifteen rows. Overflow and the default
// sentinel use the exact scene iterator. A tile never restricts a reservoir.
bool next_candidate(inout LightIterator iterator, uint4 tile, out uint row)
{
    const uint count = tile.x & 255u;
    if (count > 15u)
        return next_light(iterator, row);
    row = 0u;
    if (iterator.cursor >= count)
        return false;
    const uint slot = ++iterator.cursor;
    row = (tile[slot >> 2u] >> ((slot & 3u) * 8u)) & 255u;
    return true;
}

public bool next_direct_light(inout DirectLightSampler samples, out AnalyticLightSample candidate,
        bool count_candidates = false, bool include_primary = true, uint4 tile = uint4(255u, 0u, 0u, 0u))
{
    // Reservoir selection already covers the scene population. Tile
    // filtering must never reject a weighted winner a second time.
    const uint4 candidates = samples.resampled ? uint4(255u, 0u, 0u, 0u) : tile;
    uint row;
    [loop] while (next_candidate(samples.rows, candidates, row))
    {
        if (!include_primary && row == 0u)
            continue;
        if (count_candidates && !samples.resampled)
            ray_counter_add(15u);
        if (sample_light_row(samples.rows.position, row, candidate))
            return true;
    }
    candidate = {};
    return false;
}

#if TAJS_ALL_HIT_LIGHTS
// Count the conservative set first. Every excluded row has exactly zero
// incident light here. Rank samples include duplicates and preserve the
// exact mass of the 24-bit mapping, even for non-power-of-two populations.
void sample_light_rows(LightIterator iterator, bool spatial, uint seed, out uint population,
        out uint ranks[8], out uint rows[8])
{
    const bool bounded = spatial && !iterator.linear;
    population = iterator.light_count;
    uint row;
    if (bounded)
    {
        population = 0u;
        LightIterator counter = iterator;
        [loop] while (next_light(counter, row))
        {
            ++population;
        }
    }
    uint state = path_hash(seed ^ 0xb793e1c5u);
    [unroll] for (uint i = 0u; i < 8u; ++i)
    {
        state = path_hash(state);
        ranks[i] = (state >> 8u) % max(population, 1u);
        rows[i] = ranks[i];
    }
    // A second traversal resolves all eight draws. No per-hit heap, list
    // truncation, or dependency on the first camera's screen coverage.
    if (bounded)
    {
        uint rank = 0u;
        [loop] while (next_light(iterator, row))
        {
            [unroll] for (uint i = 0u; i < 8u; ++i)
            {
                if (rank == ranks[i])
                {
                    rows[i] = row;
                }
            }
            ++rank;
        }
    }
}
#endif

// Conditional on any previous winner, propose seven fresh light rows and
// one copy of that winner. With no history all eight proposals are fresh.
// The balance denominator is the sum of their PMFs, including duplicate
// rows. No previous target, visibility or radiance survives into this sample.
float select_direct_light(LightIterator iterator, float3 normal, uint seed, bool reuse, bool spatial, inout uint winner)
{
    const uint count = iterator.light_count;
    const uint prior = winner;
    const bool propose = reuse && prior < count;
    const uint independent = propose ? 7u : 8u;
    uint state = path_hash(seed ^ 0x4ab73c5du);
    float total = 0.0;
    float selected = 0.0;
    winner = invalid_light_index;
#if TAJS_ALL_HIT_LIGHTS
    uint population;
    uint ranks[8];
    uint rows[8];
    sample_light_rows(iterator, spatial, seed, population, ranks, rows);
    if (population == 0u)
    {
        return 0.0;
    }
#else
    const uint population = count;
#endif
    ray_counter_add(15u, 8u);
    if (propose)
    {
        ray_counter_add(16u);
    }
    [loop] for (uint i = 0u; i < 8u; ++i)
    {
#if TAJS_ALL_HIT_LIGHTS
        const uint row = rows[i];
        const uint rank = ranks[i];
#else
        state = path_hash(state);
        const uint row = i < independent ? (state >> 8u) % count : prior;
        const uint rank = row;
#endif
        // Account for the exact number of 24-bit values mapped to this row.
        const uint mass = 16777216u / population + (rank < 16777216u % population ? 1u : 0u);
        const float denominator = float(independent * mass) * (1.0 / 16777216.0) + (propose && row == prior ? 1.0 : 0.0);
        AnalyticLightSample candidate;
        if (!sample_light_row(iterator.position, row, candidate))
            continue;
        // Keep support for non-Lambertian lobes on either side. The selected
        // light still uses the full scatter evaluation and exact visibility.
        const float3 incident = candidate.incident;
        const float score = max(0.05, abs(dot(normal, candidate.direction))) * max(incident.x, max(incident.y, incident.z));
        if (!(score > 0.0))
        {
            continue;
        }
        const float weight = score / denominator;
        total += weight;
        if (path_random(state) * total < weight)
        {
            winner = row;
            selected = score;
        }
    }
    return selected > 0.0 ? total / selected : 0.0;
}

// Select a single weighted row when eligible. A small or unrepresentable
// table stays exhaustive. Zero proposal mass emits no sample. Apply scale
// once to the result after receiver evaluation and fresh visibility.
public void resample_direct_lights(inout DirectLightSampler samples, float3 normal, uint seed,
        bool reuse, bool spatial, inout uint winner)
{
    if (samples.rows.light_count <= 8u || samples.rows.light_count > 16777214u)
        return;
    samples.scale = select_direct_light(samples.rows, normal, seed, reuse, spatial, winner);
    samples.resampled = true;
    samples.rows.linear = true;
    samples.rows.cursor = samples.scale > 0.0 ? winner : 0u;
    samples.rows.light_count = samples.scale > 0.0 ? winner + 1u : 0u;
}
