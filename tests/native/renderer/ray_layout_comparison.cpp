#include "tests/native/renderer/compressed_order.h"
#include "tests/support/graphics.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/diagnostics/gpu_timestamps.h"
#include "engine/graphics/diagnostics/options.h"
#include "engine/graphics/memory/static_upload.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/transport/ray_layout.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <memory>
#include <numeric>
#include <span>
#include <vector>

namespace {
using namespace tajs;
using namespace tajs::renderer;
using namespace DirectX;
using test::require;
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
using Bytes = std::span<std::byte const>;
using Names = std::array<char const*, 11>;
constexpr Names    layouts{"binary",       "native96",       "native96_direction", "native96_batch", "native96_both", "native96_fixed",
                           "native96_xor", "native96_queue", "native96_tile",      "native96_bin",   "native96_steal"};
constexpr Names    kernels{"Binary", "Native", "Direction", "Batch", "Both", "Fixed", "Direction", "Queue", "Tile", "Bin", "Steal"};
constexpr unsigned variants = layouts.size(), warmups = 5, repetitions = 15, side = 192;
constexpr unsigned n = side * side, miss = 0xffffffffU;
static_assert(n % 1024 == 0);

double elapsed(Clock::time_point start) { return std::chrono::duration<double, std::milli>(Clock::now() - start).count(); }
std::uint64_t digest(Bytes raw) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (auto v : raw)
        hash = (hash ^ std::to_integer<unsigned char>(v)) * 1099511628211ULL;
    return hash;
}

struct Query {
    XMFLOAT3 origin;
    float    minimum;
    XMFLOAT3 direction;
    float    maximum;
};
struct Hit {
    unsigned id;
    float    distance, u, v;
};
struct Triangle {
    XMFLOAT3 a;
    unsigned id;
    XMFLOAT3 b;
    unsigned na;
    XMFLOAT3 c;
    unsigned nb;
};
static_assert(sizeof(Query) == 32 && sizeof(Hit) == 16 && sizeof(Triangle) == ray_vertex_stride);

struct NativeGroup {
    XMFLOAT3                                    origin;
    unsigned                                    header;
    std::array<std::array<unsigned char, 8>, 6> planes;
    std::array<unsigned, 8>                     links;
};
static_assert(sizeof(NativeGroup) == 96);

// Undo production spatial assignment for the original-order control.
std::vector<RayBvhNode> binary_slots(std::span<RayBvhNode const> nodes) {
    std::vector<RayBvhNode> result(nodes.begin(), nodes.end());
    require(nodes.size() % 3 == 1, "Expected a single native C8 tree");
    for (unsigned base = 1; base < nodes.size(); base += 3) {
        NativeGroup src;
        std::memcpy(&src, nodes.data() + base, sizeof(src));
        NativeGroup dst = src;
        auto const  order = test::compressed_source_order(nodes, base);
        for (unsigned slot = 0; slot < 8; ++slot) {
            for (unsigned k = 0; k < 6; ++k)
                dst.planes[k][slot] = src.planes[k][order[slot]];
            dst.links[slot] = src.links[order[slot]];
        }
        std::memcpy(result.data() + base, &dst, sizeof(dst));
    }
    return result;
}

struct Fixture {
    std::shared_ptr<assets::MeshAsset> mesh = std::make_shared<assets::MeshAsset>();
};

Fixture read_fixture(std::filesystem::path const& path) {
    std::ifstream input(path, std::ios::binary);
    auto          read = [&](auto* data, std::size_t count = 1U) {
        require(static_cast<bool>(input.read(reinterpret_cast<char*>(data), static_cast<std::streamsize>(count * sizeof(*data)))),
                "Missing or incomplete Godot Ball fixture.");
    };
    Fixture  f;
    unsigned triangles;
    read(&triangles);
    require(triangles == 75592U, "Unexpected Godot Ball fixture.");
    std::vector<XMFLOAT4> vertices(triangles * 3);
    read(vertices.data(), vertices.size());
    auto lo = vertices.front(), hi = lo;
    for (auto v : vertices) {
        lo.x = std::min(lo.x, v.x);
        lo.y = std::min(lo.y, v.y);
        lo.z = std::min(lo.z, v.z);
        hi.x = std::max(hi.x, v.x);
        hi.y = std::max(hi.y, v.y);
        hi.z = std::max(hi.z, v.z);
    }
    auto const scale = 2.F / std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z});
    for (auto& v : vertices) {
        v.x = (v.x - (lo.x + hi.x) * .5F) * scale;
        v.y = (v.y - (lo.y + hi.y) * .5F) * scale;
        v.z = (v.z - (lo.z + hi.z) * .5F) * scale;
    }
    require(digest(std::as_bytes(std::span(vertices))) == 0x31cdba63206fcdb4ULL, "Unexpected normalized Godot Ball geometry.");
    f.mesh->indices.resize(vertices.size());
    std::iota(f.mesh->indices.begin(), f.mesh->indices.end(), 0U);
    for (auto v : vertices) {
        require(std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z), "Nonfinite position.");
        f.mesh->vertices.push_back({.position = {v.x, v.y, v.z}});
    }
    return f;
}

ComPtr<ID3D12RootSignature> make_root(graphics::Device& device) {
    std::array<D3D12_ROOT_PARAMETER, 7> parameters{};
    constexpr std::array<unsigned, 4>   registers{4, 5, 6, 117};
    for (unsigned i = 0; i < 4; ++i) {
        parameters[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameters[i].Descriptor.ShaderRegister = registers[i];
    }
    parameters[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[4].Constants = {.ShaderRegister = 3, .RegisterSpace = 0, .Num32BitValues = 4};
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    range.NumDescriptors = 1;
    parameters[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[5].DescriptorTable = {1, &range};
    D3D12_ROOT_SIGNATURE_DESC desc{};
    parameters[6].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[6].Descriptor.ShaderRegister = 1;
    desc.NumParameters = 7;
    desc.pParameters = parameters.data();
    ComPtr<ID3DBlob> serialized, error;
    graphics::check(D3D12SerializeRootSignature(&desc, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error), "Serialize replay root");
    ComPtr<ID3D12RootSignature> root;
    graphics::check(
        device.native().CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root)),
        "Create replay root");
    return root;
}

struct Pipeline {
    ComPtr<ID3D12PipelineState> shader;
    ComPtr<ID3D12Resource>      nodes, positions;
};

struct Result {
    std::vector<Hit>             oracle;
    std::array<double, variants> median{}, tail{};
    unsigned                     failures = 0;
};

// Equal ray counts, rotating trial order, no readback or upload inside a GPU interval.
// Steal owns one atomic cursor per persistent group. Keep in sync with ValidateLayoutReset.
constexpr unsigned workers = 128;
static_assert(side == 192 && n % (workers * 32) == 0 && n % 256 == 0);
Result replay(graphics::Device& device, ID3D12RootSignature& root, std::array<Pipeline, variants> const& pipelines,
              std::span<Query const> queries, std::string_view label, bool shadow, bool alpha, bool measure) {
    constexpr auto           state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    std::array const         inputs{graphics::StaticBufferUpload{std::as_bytes(queries), state, L"Matched ray set"}};
    auto const               rays = graphics::upload_static_buffers(device, inputs);
    graphics::DescriptorHeap heap(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                                  L"Layout replay");
    auto output = graphics::create_texture_2d(device.native(), 1024, n * variants / 1024, DXGI_FORMAT_R32G32B32A32_UINT,
                                              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R32G32B32A32_UINT;
    view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device.native().CreateUnorderedAccessView(output.Get(), nullptr, &view, heap.cpu(0));
    auto counter =
        graphics::create_buffer(device.native(), workers * sizeof(unsigned), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                L"Ray queue", graphics::MemorySubsystem::General, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    graphics::GpuTimestamps timer(device, 2U * repetitions * variants - 1U);
    auto const              reset = test::compute_pipeline(device, root, test::shader_assets() / "ValidateLayoutReset.dxil");
    auto&                   list = device.begin();
    auto*                   raw = heap.native();
    list.SetDescriptorHeaps(1, &raw);
    list.SetComputeRootSignature(&root);
    list.SetComputeRootShaderResourceView(0, rays[0]->GetGPUVirtualAddress());
    list.SetComputeRootDescriptorTable(5, heap.gpu(0));
    graphics::Device::transition(list, *counter.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list.SetComputeRootUnorderedAccessView(6, counter->GetGPUVirtualAddress());
    unsigned slot = 0;
    for (unsigned round = 0; round < (measure ? warmups + repetitions : 1U); ++round) {
        for (unsigned i = 0; i < variants; ++i) {
            auto const  v = (i + round) % variants;
            auto const& p = pipelines[v];
            list.SetPipelineState(p.shader.Get());
            list.SetComputeRootShaderResourceView(1, p.nodes->GetGPUVirtualAddress());
            list.SetComputeRootShaderResourceView(2, p.positions->GetGPUVirtualAddress());
            list.SetComputeRootShaderResourceView(3, p.nodes->GetGPUVirtualAddress());
            unsigned const constants[]{n, v * n, static_cast<unsigned>(shadow), static_cast<unsigned>(alpha)};
            list.SetComputeRoot32BitConstants(4, 4, constants, 0);
            if (round >= warmups)
                timer.stamp(list, slot++);
            std::string_view const kernel = kernels[v];
            if (kernel == "Queue" || kernel == "Steal") {
                list.SetPipelineState(reset.Get());
                list.Dispatch(1, 1, 1);
                tajs::graphics::Device::order_uav(list, nullptr, D3D12_BARRIER_SYNC_COMPUTE_SHADING);
                list.SetPipelineState(p.shader.Get());
                list.Dispatch(workers, 1, 1);
            } else
                list.Dispatch(n / (kernel == "Bin" ? 256U : 64U), 1, 1);
            if (round >= warmups)
                timer.stamp(list, slot++);
            tajs::graphics::Device::order_uav(list, nullptr, D3D12_BARRIER_SYNC_COMPUTE_SHADING);
        }
    }
    if (measure)
        timer.resolve(list);
    device.submit(true);
    auto const bytes = device.read_texture_2d(*output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    require(bytes.size() == variants * n * sizeof(Hit), "Incomplete matched result texture.");
    Result result;
    result.oracle.resize(n);
    std::memcpy(result.oracle.data(), bytes.data(), n * sizeof(Hit));
    unsigned hits = 0;
    for (auto const& hit : result.oracle) {
        require(hit.id == miss || hit.id < 75592U, "Binary walk overflow or invalid source.");
        hits += hit.id != miss;
    }
    std::cout << std::format("{} cutout={} rays={} digest={:016x} hits={} ", label, alpha, n, digest(std::as_bytes(queries)), hits);
    for (unsigned v = 1; v < variants; ++v) {
        unsigned errors = 0;
        for (unsigned i = 0; i < n; ++i) {
            auto const expected = result.oracle[i];
            auto const actual = test::read_pixel<Hit>(bytes, v * n + i);
            bool       same = actual.id == miss ? expected.id == miss : expected.id != miss && actual.id < 75592U;
            if (same && !shadow && actual.id != miss)
                same = expected.id == actual.id && std::abs(expected.distance - actual.distance) <= 2.e-5F &&
                       std::abs(expected.u - actual.u) <= 2.e-5F && std::abs(expected.v - actual.v) <= 2.e-5F;
            if (!same && errors++ == 0)
                std::cout << std::format("[first {} mismatch ray={} binary={}/{} actual={}/{}] ", layouts[v], i, expected.id,
                                         expected.distance, actual.id, actual.distance);
        }
        result.failures += errors;
        std::cout << layouts[v] << "_mismatch=" << errors << " ";
    }
    std::cout << '\n';
    if (measure && !result.failures) {
        auto const times = timer.read_result();
        require(times.status == diagnostics::Status::Valid, "GPU timestamps unavailable.");
        for (unsigned v = 0; v < variants; ++v) {
            std::array<double, repetitions> ms{};
            for (unsigned r = 0; r < repetitions; ++r)
                ms[r] = times.milliseconds.at(2U * (r * variants + (v + variants - (r + warmups) % variants) % variants));
            std::ranges::sort(ms);
            result.median[v] = ms[repetitions / 2];
            result.tail[v] = ms.back();
        }
    }
    return result;
}

XMFLOAT3 vector3(FXMVECTOR v) {
    XMFLOAT3 out;
    XMStoreFloat3(&out, v);
    return out;
}

std::vector<Query> primary() {
    std::vector<Query> rays(n);
    for (unsigned i = 0; i < n; ++i) {
        float const x = 2.2F * ((static_cast<float>(i % side) + .37F) / side - .5F);
        float const y = 2.2F * ((static_cast<float>(i / side) + .61F) / side - .5F);
        auto const  eye = XMVectorSet(.2F, .1F, 3.F, 0);
        auto const  target = XMVectorSet(x, y, 0, 0);
        rays[i] = i < side ? Query{{x, y, 3}, 0, {0, 0, -1}, 100} : Query{vector3(eye), 0, vector3(XMVector3Normalize(target - eye)), 100};
    }
    return rays;
}

float uniform(unsigned x) {
    x = (x ^ (x >> 16U)) * 0x7feb352dU;
    x = (x ^ (x >> 15U)) * 0x846ca68bU;
    return static_cast<float>((x ^ (x >> 16U)) >> 8U) / 16777216.F;
}

std::vector<Query> bounce(Fixture const& f, std::span<Query const> input, std::span<Hit const> hits, bool shadow) {
    std::vector<Query> rays;
    rays.reserve(n);
    for (unsigned i = 0; i < n; ++i) {
        if (hits[i].id == miss)
            continue;
        auto const& v = f.mesh->vertices;
        auto const  first = 3U * hits[i].id;
        auto const  a = XMLoadFloat3(&v[first].position);
        auto const  b = XMLoadFloat3(&v[first + 1].position);
        auto const  c = XMLoadFloat3(&v[first + 2].position);
        auto        normal = XMVector3Normalize(XMVector3Cross(b - a, c - a));
        auto const  direction = XMLoadFloat3(&input[i].direction);
        if (XMVectorGetX(XMVector3Dot(normal, direction)) > 0)
            normal = -normal;
        auto const origin = XMLoadFloat3(&input[i].origin) + direction * hits[i].distance + normal * .00001F;
        if (shadow) {
            auto const delta = XMVectorSet(1.5F * uniform(i), 3.5F, -3.5F, 0) - origin;
            rays.push_back({vector3(origin), 0, vector3(XMVector3Normalize(delta)), XMVectorGetX(XMVector3Length(delta))});
        } else {
            auto const tangent = XMVector3Normalize(
                XMVector3Cross(normal, std::abs(XMVectorGetY(normal)) < .9F ? XMVectorSet(0, 1, 0, 0) : XMVectorSet(1, 0, 0, 0)));
            auto const radius = std::sqrt(uniform(i)), angle = XM_2PI * uniform(i ^ 0x237da119U);
            auto const out = (tangent * std::cos(angle) + XMVector3Cross(normal, tangent) * std::sin(angle)) * radius +
                             normal * std::sqrt(1.F - radius * radius);
            rays.push_back({vector3(origin), 0, vector3(XMVector3Normalize(out)), 100});
        }
    }
    auto const unique = rays.size();
    require(unique > 0, "No primary hit for secondary fixtures.");
    std::cout << "Primary hit seeds " << unique << ", cycling to fill the fixed dispatch.\n";
    for (unsigned i = 0; rays.size() < n; ++i)
        rays.push_back(rays[i % unique]);
    return rays;
}

std::vector<Query> boundary(Fixture const& f, std::span<Query const> primary, std::span<Hit const> hits) {
    std::vector<Query> probes;
    probes.reserve(n);
    for (unsigned i = 0; i < n && probes.size() < n; ++i) {
        if (hits[i].id == miss)
            continue;
        auto const distance = hits[i].distance;
        Query      q = primary[i];
        q.maximum = distance;
        probes.push_back(q);
        q.maximum = std::nextafter(distance, 0.F);
        probes.push_back(q);
        q.minimum = q.maximum = distance;
        probes.push_back(q);
        auto const row = 3U * hits[i].id;
        auto const a = XMLoadFloat3(&f.mesh->vertices[row].position);
        auto const b = XMLoadFloat3(&f.mesh->vertices[row + 1].position);
        auto const midpoint = vector3((a + b) * .5F);
        probes.push_back({{midpoint.x, midpoint.y, 3}, 0, {0, 0, -1}, 10});
    }
    require(probes.size() == n, "Insufficient boundary rays.");
    return probes;
}

TEST(RendererRayLayoutHardware, GodotBallControl) {
    wchar_t*    path = nullptr;
    std::size_t length = 0;
    if (_wdupenv_s(&path, &length, L"TAJS_CWBVH_FIXTURE") != 0 || !path) {
        GTEST_SKIP() << "Set TAJS_CWBVH_FIXTURE to the prepared Godot Ball ball.raw file.";
    }
    std::unique_ptr<wchar_t, decltype(&std::free)> owned(path, std::free);
    auto const                                     f = read_fixture(path);
    graphics::Device                               device(test::validation());
    if (!device.timestamp_frequency() || !graphics::graphics_diagnostics_options().gpu_timestamps ||
        device.diagnostics_status().gpu_validation) {
        GTEST_SKIP() << "Layout comparison requires GPU timestamps without GPU validation instrumentation.";
    }
    if (!device.capabilities().wave_operations)
        GTEST_SKIP() << "Persistent wave queue requires wave intrinsics.";
    auto const luid = device.native().GetAdapterLuid();
    std::cout << std::format(
        "LUID={:08x}{:08x} API validation={} one normalized BLAS, double-sided vertices ABC, 48 B/triangle, alpha=(source%13!=0||u+v<0.6)\n",
        static_cast<unsigned>(luid.HighPart), luid.LowPart, device.diagnostics_status().api_validation);
    auto       start = Clock::now();
    auto const blas = build_ray_blas(f.mesh->vertices, f.mesh->indices, {}, scene::RayBuildMethod::BinnedSah);
    auto const build_ms = elapsed(start);
    ASSERT_EQ(blas->triangles().size(), f.mesh->indices.size() / 3);
    start = Clock::now();
    std::array const        meshes{blas};
    PackedRayGeometry const atlas(meshes);
    auto const              atlas_ms = elapsed(start);
    start = Clock::now();
    auto const packed = gpu_ray_nodes(atlas, scene::RayTraversalMethod::Compressed8);
    auto const c8_ms = elapsed(start);
    ASSERT_EQ(gpu_ray_traversal(packed.nodes.front()), scene::RayTraversalMethod::Compressed8);
    ASSERT_EQ(packed.nodes.front().left_or_first, 0x80000001U);
    auto pose = *f.mesh;
    pose.previous_pose_source = f.mesh;
    pose.previous_pose_valid = pose.deformation_active = true;
    for (auto& vertex : pose.vertices) {
        pose.previous_positions.push_back(vertex.position);
        vertex.position.y *= 1.01F;
    }
    start = Clock::now();
    auto const refit = blas->try_refit(pose);
    auto const refit_ms = elapsed(start);
    ASSERT_TRUE(refit);
    start = Clock::now();
    std::array const moved{refit};
    auto const       updated = gpu_ray_nodes(PackedRayGeometry(moved), scene::RayTraversalMethod::Compressed8);
    auto const       repack_ms = elapsed(start);
    ASSERT_EQ(gpu_ray_traversal(updated.nodes.front()), scene::RayTraversalMethod::Compressed8);
    std::cout << std::format("CPU single ms native SAH+attributes={} atlas={} C8_pack={} y*1.01_refit={} refit_atlas_pack={}\n", build_ms,
                             atlas_ms, c8_ms, refit_ms, repack_ms);
    std::vector<Triangle> triangles;
    triangles.reserve(blas->triangles().size());
    for (auto const& t : blas->triangles())
        triangles.push_back({t.a, t.source_triangle, t.b, t.normal_a, t.c, t.normal_b});
    start = Clock::now();
    auto const  original = binary_slots(packed.nodes);
    auto const& reordered = packed.nodes;
    auto const  reorder_ms = elapsed(start);
    std::cout << std::format("Extra CPU ms restore_binary_slots={}\n", reorder_ms);
    auto const                     root = make_root(device);
    std::array<Pipeline, variants> pipelines{};
    auto const                     as_bytes = [](auto const& data) -> Bytes { return std::as_bytes(std::span(data)); };
    std::array<Bytes, variants>    nodes{std::as_bytes(blas->nodes()), as_bytes(original),  as_bytes(reordered), as_bytes(original),
                                         as_bytes(reordered),          as_bytes(original),  as_bytes(original),  as_bytes(reordered),
                                         as_bytes(reordered),          as_bytes(reordered), as_bytes(reordered)};
    constexpr auto                 state = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
    for (unsigned v = 0; v < variants; ++v) {
        auto const file = test::shader_assets() / std::format("ValidateLayout{}.dxil", kernels[v]);
        auto const shader = graphics::load_shader(file);
        auto&      p = pipelines[v];
        p.shader = test::compute_pipeline(device, *root.Get(), file);
        auto const                                  data = as_bytes(triangles);
        std::array<graphics::StaticBufferUpload, 2> uploads{
            {{nodes[v], state, L"Matched nodes"}, {data, state, L"Matched triangle stream"}}};
        device.wait_idle();
        start = Clock::now();
        auto buffers = graphics::upload_static_buffers(device, uploads);
        device.wait_idle();
        auto const upload_ms = elapsed(start);
        p.nodes = buffers[0];
        p.positions = buffers[1];
        std::cout << std::format("{} nodes={} triangle_B={} dxil_fnv={:016x} upload+fence_ms={}\n", layouts[v], nodes[v].size(),
                                 data.size(), digest(shader), upload_ms);
    }
    auto const rays = primary();
    auto const primary_hits = replay(device, *root.Get(), pipelines, rays, "primary", false, true, true);
    ASSERT_EQ(primary_hits.failures, 0U) << "Discard all timings on any hit mismatch";
    auto const& hits = primary_hits.oracle;
    auto const  edge = replay(device, *root.Get(), pipelines, boundary(f, rays, hits), "inclusive, exclusive, zero-length and shared-edge",
                              false, true, false);
    ASSERT_EQ(edge.failures, 0U);
    // Agreement alone can hide a shared false negative. Replaying a known
    // nearest distance at either endpoint must still select that primitive.
    unsigned index = 0;
    for (auto const& hit : hits) {
        if (hit.id == miss || index == n) {
            continue;
        }
        ASSERT_EQ(edge.oracle[index].id, hit.id) << "Inclusive maximum at ray " << index;
        ASSERT_EQ(edge.oracle[index + 1U].id, miss) << "Preceding float at ray " << index;
        ASSERT_EQ(edge.oracle[index + 2U].id, hit.id) << "Zero-length interval at ray " << index;
        index += 4U;
    }
    ASSERT_EQ(index, n);
    auto const diffuse = replay(device, *root.Get(), pipelines, bounce(f, rays, hits, false), "diffuse", false, true, true);
    auto const shadow = replay(device, *root.Get(), pipelines, bounce(f, rays, hits, true), "bounded_shadow", true, true, true);
    auto const opaque = replay(device, *root.Get(), pipelines, rays, "opaque_primary", false, false, true);
    ASSERT_EQ(diffuse.failures + shadow.failures + opaque.failures, 0U) << "Discard all timings on any hit mismatch";
    auto const report = [](std::string_view label, Result const& result) {
        std::cout << label;
        for (unsigned v = 0; v < variants; ++v) {
            std::cout << std::format(" {} p50/p95 GPU ms={:.6f}/{:.6f}", layouts[v], result.median[v], result.tail[v]);
        }
        std::cout << '\n';
    };
    report("primary", primary_hits);
    report("diffuse", diffuse);
    report("bounded_shadow", shadow);
    report("opaque_primary", opaque);
}
} // namespace
