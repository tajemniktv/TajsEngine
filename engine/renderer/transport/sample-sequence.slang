module sample_sequence;

// Pixel-sample sequence v1. Direct-light proposals derive a separate stream
// from the supplied seed and never advance the continuation sequence.
public uint path_hash(uint input)
{
    const uint state = input * 747796405u + 2891336453u;
    const uint word =((state >>((state >> 28u) + 4u)) ^ state) * 277803737u;
    return(word >> 22u) ^ word;
}

public float path_random(inout uint state)
{
    state = path_hash(state);
    return float(state >> 8u) *(1.0 / 16777216.0);
}
