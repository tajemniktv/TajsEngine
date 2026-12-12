#include "tests/support/graphics.h"

#include "engine/assets/asset_database.h"
#include "engine/graphics/diagnostics/gpu_timestamps.h"
#include "engine/graphics/resources/resource.h"
#include "engine/physics/physics_world.h"

#include <DirectXMath.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <format>
#include <iostream>
#include <span>
#include <vector>

namespace {
using namespace tajs;
using namespace tajs::scene;
using Microsoft::WRL::ComPtr;
using Point = DirectX::XMFLOAT3;
using Clock = std::chrono::steady_clock;
constexpr unsigned   ticks = 500, warmup = 16;
constexpr float      tick_seconds = .02F;
constexpr std::array wind{0.F, -20.F, 20.F, 4.F, -4.F, 10.F, -10.F, 1.F};
static_assert(cloth_side == 9 && cloth_vertices == 81 && wind.size() == cloth_panel_limit && cloth_panel_limit == 8);

struct Particle {
    Point position;
    float wind_z;
    Point velocity;
    float padding;
};
static_assert(sizeof(Particle) == 32 && offsetof(Particle, wind_z) == 12 && offsetof(Particle, velocity) == 16);
using Panel = std::array<Particle, cloth_vertices>;
using Frame = std::array<Panel, cloth_panel_limit>;
static_assert(sizeof(Frame) == 8 * 81 * 32);

Point difference(Point a, Point b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
float length(Point p) { return std::sqrt(p.x * p.x + p.y * p.y + p.z * p.z); }
void add_scaled(Point& p, Point d, float scale) {
    p.x += d.x * scale;
    p.y += d.y * scale;
    p.z += d.z * scale;
}

float correction_scale(float distance, bool pinned) { return (1.F - .25F / std::max(distance, 1.e-8F)) * (pinned ? 1.F : .5F); }

void scalar_edge(Point& a, Point& b, bool pinned) {
    auto const delta = difference(b, a);
    auto const scale = correction_scale(length(delta), pinned);
    if (!pinned) {
        add_scaled(a, delta, scale);
    }
    add_scaled(b, delta, -scale);
}

void directx_edge(Point& a, Point& b, bool pinned) {
    using namespace DirectX;
    auto const start = XMLoadFloat3(&a);
    auto const end = XMLoadFloat3(&b);
    auto const delta = XMVectorSubtract(end, start);
    auto const correction = XMVectorScale(delta, correction_scale(XMVectorGetX(XMVector3Length(delta)), pinned));
    if (!pinned) {
        XMStoreFloat3(&a, XMVectorAdd(start, correction));
    }
    XMStoreFloat3(&b, XMVectorSubtract(end, correction));
}

// Structural distance constraints only. With uniform loads normal to a flat
// panel, there is no applied shear. This is not Jolt's constraint graph.
template <auto project> void step_panel(Panel& panel) {
    constexpr float                   dt = tick_seconds / 8;
    std::array<Point, cloth_vertices> predicted{};
    for (unsigned step = 0; step < 8; ++step) {
        for (unsigned i = 0; i < cloth_vertices; ++i) {
            auto& p = panel[i];
            predicted[i] = p.position;
            if (i >= cloth_side) {
                auto& v = p.velocity;
                v = {v.x * (1 - dt), v.y * (1 - dt) - 9.81F * dt, v.z * (1 - dt) + p.wind_z * dt};
                add_scaled(predicted[i], v, dt);
            }
        }
        for (unsigned parity = 0; parity < 2; ++parity) {
            for (unsigned y = parity; y + 1 < cloth_side; y += 2) {
                for (unsigned x = 0; x < cloth_side; ++x) {
                    unsigned const i = y * cloth_side + x;
                    project(predicted[i], predicted[i + cloth_side], i < cloth_side);
                }
            }
            for (unsigned y = 1; y < cloth_side; ++y) {
                for (unsigned x = parity; x + 1 < cloth_side; x += 2) {
                    unsigned const i = y * cloth_side + x;
                    project(predicted[i], predicted[i + 1], false);
                }
            }
        }
        for (unsigned i = cloth_side; i < cloth_vertices; ++i) {
            auto&      p = panel[i];
            auto const delta = difference(predicted[i], p.position);
            p.velocity = {delta.x / dt, delta.y / dt, delta.z / dt};
            p.position = predicted[i];
        }
    }
}

double run_gpu(graphics::Device& device, std::span<Frame> frames) {
    std::array<D3D12_ROOT_PARAMETER, 1> parameters{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    D3D12_ROOT_SIGNATURE_DESC description{};
    description.NumParameters = 1;
    description.pParameters = parameters.data();
    ComPtr<ID3DBlob> serialized, errors;
    graphics::check(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &errors),
                    "Serialize cloth solver root");
    ComPtr<ID3D12RootSignature> root;
    graphics::check(
        device.native().CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root)),
        "Create cloth solver root");
    auto const pipeline = test::compute_pipeline(device, *root.Get(), test::shader_assets() / "ClothSolver.dxil");
    auto const initial = device.upload(std::as_bytes(frames.first(1)));
    auto const history =
        graphics::create_buffer(device.native(), frames.size_bytes(), D3D12_HEAP_TYPE_DEFAULT, D3D12_RESOURCE_STATE_COMMON,
                                L"Cloth solver history", graphics::MemorySubsystem::General, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
    auto const              readback = graphics::create_buffer(device.native(), frames.size_bytes(), D3D12_HEAP_TYPE_READBACK,
                                                               D3D12_RESOURCE_STATE_COPY_DEST, L"Cloth solver readback");
    graphics::GpuTimestamps timer(device, 1);
    auto&                   list = device.begin();
    list.CopyBufferRegion(history.Get(), 0, initial.Get(), 0, sizeof(Frame));
    graphics::Device::transition(list, *history.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    list.SetComputeRootSignature(root.Get());
    list.SetPipelineState(pipeline.Get());
    D3D12_RESOURCE_BARRIER const barrier{
        .Type = D3D12_RESOURCE_BARRIER_TYPE_UAV, .Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE, .UAV = {.pResource = history.Get()}};
    for (unsigned t = 0; t < ticks; ++t) {
        if (t == warmup) {
            timer.stamp(list, 0);
        }
        list.SetComputeRootUnorderedAccessView(0, history->GetGPUVirtualAddress() + t * sizeof(Frame));
        list.Dispatch(cloth_panel_limit, 1, 1);
        list.ResourceBarrier(1, &barrier);
    }
    timer.stamp(list, 1);
    timer.resolve(list);
    graphics::Device::transition(list, *history.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    list.CopyBufferRegion(readback.Get(), 0, history.Get(), 0, frames.size_bytes());
    device.submit(true);
    void* data = nullptr;
    graphics::check(readback->Map(0, nullptr, &data), "Read back cloth solver history");
    std::memcpy(frames.data(), data, frames.size_bytes());
    constexpr D3D12_RANGE no_write{};
    readback->Unmap(0, &no_write);
    auto const result = timer.read_result();
    test::require(result.status == diagnostics::Status::Valid && result.milliseconds.front() > 0, "Invalid cloth queue timestamps.");
    return result.milliseconds.front() * 1000 / (ticks - warmup);
}

double time_cpu(auto step) {
    for (unsigned t = 0; t < warmup; ++t) {
        step(t);
    }
    auto const start = Clock::now();
    for (unsigned t = warmup; t < ticks; ++t) {
        step(t);
    }
    return std::chrono::duration<double, std::micro>(Clock::now() - start).count() / (ticks - warmup);
}
template <auto project> double time_projection(std::span<Frame> frames) {
    return time_cpu([&](unsigned t) {
        frames[t + 1] = frames[t];
        for (auto& panel : frames[t + 1]) {
            step_panel<project>(panel);
        }
    });
}

SceneDocument cloth_level() {
    SceneDocument level;
    for (auto w : wind) {
        level.insert({.name = "Panel", .components = {.cloth_panel = ClothPanelComponent{.wind_mps2 = w}}});
    }
    return level;
}

Frame initial_frame(std::span<ClothPose const> rest) {
    test::require(rest.size() == wind.size(), "Expected the full eight-panel workload.");
    Frame initial{};
    for (unsigned p = 0; p < wind.size(); ++p) {
        test::require(rest[p].wind_mps2.z == wind[p], "Unexpected panel wind or order.");
        for (unsigned i = 0; i < cloth_vertices; ++i) {
            initial[p][i] = {rest[p].offsets[i], wind[p], {}, 0};
        }
    }
    return initial;
}
} // namespace

TEST(SceneCloth, DirectXMathProjection) {
    auto const         level = cloth_level();
    auto const         rest = rest_cloth_panels(level, validate_scene(level));
    std::vector<Frame> scalar(ticks + 1), directx(ticks + 1);
    scalar[0] = directx[0] = initial_frame(rest);
    // Alternate order. Both solvers write the full trajectory from the same
    // rest pose. Inspect every result outside the timed interval.
    std::array<double, 8> scalar_us{}, directx_us{};
    float                 position_error = 0, speed_error = 0;
    for (unsigned run = 0; run < scalar_us.size(); ++run) {
        if (run % 2 == 0) {
            scalar_us[run] = time_projection<scalar_edge>(scalar);
            directx_us[run] = time_projection<directx_edge>(directx);
        } else {
            directx_us[run] = time_projection<directx_edge>(directx);
            scalar_us[run] = time_projection<scalar_edge>(scalar);
        }
        for (unsigned t = 1; t <= ticks; ++t) {
            for (unsigned p = 0; p < wind.size(); ++p) {
                for (unsigned i = 0; i < cloth_vertices; ++i) {
                    auto const& a = scalar[t][p][i];
                    auto const& b = directx[t][p][i];
                    float const dp = length(difference(a.position, b.position));
                    float const dv = length(difference(a.velocity, b.velocity));
                    if (!std::isfinite(dp) || !std::isfinite(dv) ||
                        (i < cloth_side && length(difference(b.position, rest[p].offsets[i])) != 0)) {
                        FAIL() << "Invalid projection at run " << run << ", tick " << t << ", panel " << p << ", vertex " << i;
                    }
                    position_error = std::max(position_error, dp);
                    speed_error = std::max(speed_error, dv);
                }
            }
        }
    }
    auto const median = [](auto values) {
        std::ranges::sort(values);
        return (values[3] + values[4]) / 2;
    };
    std::cout << std::format("Cloth 8x9x9, 500 ticks at 20 ms, 16 warmup, median of 8 runs in us/tick: scalar {:.3f}, DirectXMath {} "
                             "edge projection {:.3f}. Peak position error {:.7f} m, velocity error {:.7f} m/s.\n",
                             median(scalar_us), DIRECTX_MATH_VERSION, median(directx_us), position_error, speed_error);
    // A centimeter of drift over 4000 FP32 substeps is 4% of one edge.
    EXPECT_LT(position_error, .01F);
    // Independent check that both implementations actually advanced.
    EXPECT_LT(directx.back()[1].back().position.z, -1.5F);
    EXPECT_GT(directx.back()[2].back().position.z, 1.5F);
}

TEST(SceneClothSolverGpu, PinnedPanels) {
    auto const            level = cloth_level();
    assets::AssetDatabase database;
    physics::PhysicsWorld world(level, database);
    auto const            rest = world.cloth_poses();
    std::vector<Frame>    cpu(ticks + 1), gpu(ticks + 1);
    gpu[0] = cpu[0] = initial_frame(rest);
    graphics::Device device(test::use_warp(), test::validation());
    double const     gpu_us = run_gpu(device, gpu);
    double const     cpu_us = time_projection<scalar_edge>(cpu);
    double const     jolt_us = time_cpu([&](unsigned) { world.step(tick_seconds); });
    auto const       settled = world.cloth_poses();
    ASSERT_EQ(settled.size(), wind.size());
    float error = 0, stretch = 0, equilibrium_error = 0, jolt_error = 0;
    for (unsigned t = 1; t <= ticks; ++t) {
        for (unsigned p = 0; p < wind.size(); ++p) {
            auto const& panel = gpu[t][p];
            for (unsigned i = 0; i < cloth_vertices; ++i) {
                auto const  pos = panel[i].position;
                float const distance = length(difference(pos, cpu[t][p][i].position));
                if (!std::isfinite(distance) || !std::isfinite(length(panel[i].velocity)) ||
                    (i < cloth_side && length(difference(pos, rest[p].offsets[i])) != 0)) {
                    FAIL() << "Nonfinite state or loose seam at tick " << t << ", panel " << p << ", vertex " << i;
                }
                error = std::max(error, distance);
                auto const edge = [&](unsigned other) {
                    stretch = std::max(stretch, std::abs(length(difference(pos, panel[other].position)) / .25F - 1.F));
                };
                if (i >= cloth_side) {
                    edge(i - cloth_side);
                }
                if (i % cloth_side) {
                    edge(i - 1);
                }
            }
        }
    }
    // At equilibrium the 2 m sheet hangs along the resultant acceleration.
    for (unsigned p = 0; p < wind.size(); ++p) {
        Point const gravity_wind{0, -9.81F, wind[p]};
        for (unsigned x = 0; x < cloth_side; ++x) {
            Point target = rest[p].offsets[x];
            add_scaled(target, gravity_wind, 2.F / length(gravity_wind));
            unsigned const hem = cloth_vertices - cloth_side + x;
            equilibrium_error = std::max(equilibrium_error, length(difference(gpu.back()[p][hem].position, target)));
            float const baseline = length(difference(settled[p].offsets[hem], target));
            ASSERT_TRUE(std::isfinite(baseline));
            jolt_error = std::max(jolt_error, baseline);
        }
    }
    std::cout << std::format("Cloth 8x9x9, 500 ticks at 20 ms, last 484 mean us/tick: scalar PBD {:.3f}, {} queue PBD {:.3f}, "
                             "Jolt world step {:.3f}. Peak PBD CPU/GPU error {:.6f} m, edge strain {:.6f}, final peak hem error "
                             "PBD {:.6f} m, Jolt {:.6f} m.\n",
                             cpu_us, test::use_warp() ? "WARP" : "hardware", gpu_us, jolt_us, error, stretch, equilibrium_error,
                             jolt_error);
    // Allow FP32 integration drift of 4% of one 25 cm edge over 4000 substeps.
    EXPECT_LT(error, .01F);
    // Same physical budgets as SceneCloth, applied across all winds and hem vertices.
    EXPECT_LT(stretch, .08F);
    EXPECT_LT(equilibrium_error, .15F);
    EXPECT_LT(jolt_error, .15F);
}
