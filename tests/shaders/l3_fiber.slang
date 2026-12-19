import materials.fiber;

RWStructuredBuffer<float4> results : register(u0);

[shader("compute")]
[numthreads(64, 1, 1)]
void L3Fiber(uint3 id : SV_DispatchThreadID)
{
    const uint i = id.x;
    if (i >= 6u * 40960u) return;
    const uint scenario = i / 40960u;
    const float3 view = scenario % 3u == 0u ? float3(0, 0, 1) :
                        scenario % 3u == 1u ? float3(.6, 0, .8) : float3(-.48, .64, .6);
    FiberMaterial m = {};
    m.absorption = scenario < 3u ? float3(0) : float3(.1, .5, 1.3);
    m.beta_m = .5;
    m.beta_n = .375;
    m.alpha_degrees = scenario < 3u ? 0 : 3;
    const uint slot = i % 40960u;
    const uint rows = slot < 8192u ? 64u : 128u;
    const uint index = slot < 8192u ? slot : slot - 8192u;
    const uint cols = 2u * rows;
    const float x = (float(index / cols) + .5) * 2.0 / float(rows) - 1.0;
    const float phi = 6.28318530718 * (float(index % cols) + .5) / float(cols);
    const float3 l = float3(x, sqrt(1.0 - x * x) * float2(cos(phi), sin(phi)));
    const FiberEvaluation f = fiber_evaluate(fiber_context(m, 1.55, view), l);
    results[i] = float4(f.response, f.pdf);
}
