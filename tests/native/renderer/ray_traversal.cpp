#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"

#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/graphics/resources/resource.h"
#include "engine/renderer/transport/ray_acceleration.h"
#include "engine/renderer/transport/ray_build_queue.h"
#include "engine/renderer/transport/ray_layout.h"

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <vector>

namespace {
using namespace tajs;
using namespace tajs::renderer;
using Microsoft::WRL::ComPtr;

constexpr unsigned query_count = 259; // Four full groups of 64 lanes and a partial group.
constexpr unsigned modes = 5;
constexpr unsigned invalid = std::numeric_limits<unsigned>::max();

struct Query {
    DirectX::XMFLOAT3 origin;
    float             minimum;
    DirectX::XMFLOAT3 direction;
    float             maximum;
};
static_assert(sizeof(Query) == 32);

auto layered_mesh(unsigned layers = 128, scene::RayBuildMethod method = scene::RayBuildMethod::Median) {
    // All depth layers overlap for the central rays. The first descent needs
    // more than two pending items, even though the closest hit later prunes most.
    std::vector<assets::MeshVertex> vertices;
    std::vector<std::uint32_t>      indices;
    for (unsigned i = 0; i < layers; ++i) {
        float const z = .25F * static_cast<float>((i * 73U) % 128U);
        vertices.push_back({.position = {-4, -3, z}});
        vertices.push_back({.position = {4, -3, z}});
        vertices.push_back({.position = {0, 3, z}});
        indices.insert(indices.end(), {3U * i, 3U * i + 1U, 3U * i + 2U});
    }
    return build_ray_blas(vertices, indices, {}, method);
}

auto traversal_atlas() {
    auto const shared = layered_mesh(9);
    // Include a single-leaf mesh, 2-, 3- and 4-child groups, duplicate
    // mesh references, and deeper trees with nonzero absolute offsets.
    std::array const meshes{layered_mesh(1), layered_mesh(8),
                            shared,          layered_mesh(128, scene::RayBuildMethod::BinnedSah),
                            shared,          layered_mesh(107, scene::RayBuildMethod::Morton)};
    return PackedRayGeometry(meshes);
}

using NodeWords = std::array<std::uint32_t, 8>;
constexpr std::uint32_t alternate_root = 0x8000'0000U;

TEST(RendererRayTraversal, StacklessSkipsWholeSubtrees) {
    auto const atlas = traversal_atlas();
    auto const binary = gpu_ray_nodes(atlas, scene::RayTraversalMethod::Binary);
    auto const nodes = gpu_ray_nodes(atlas, scene::RayTraversalMethod::Stackless);
    ASSERT_EQ(nodes.size(), binary.size());
    ASSERT_TRUE(std::ranges::equal(std::as_bytes(std::span(binary)), std::as_bytes(atlas.nodes())));
    for (auto const& mesh : atlas.meshes()) {
        auto const root = atlas.root(*mesh);
        auto const end = root + mesh->nodes().size();
        for (auto i = root; i < end; ++i) {
            SCOPED_TRACE(i);
            auto expected = binary[i];
            if ((expected.right_or_count & ray_bvh_leaf_flag) == 0) {
                // In preorder the rightmost leaf immediately precedes the
                // next subtree, including when a whole mesh is rejected.
                auto last = i;
                while ((binary[last].right_or_count & ray_bvh_leaf_flag) == 0) {
                    last = binary[last].right_or_count;
                }
                expected.left_or_first = (last + 1U) | (i == root ? alternate_root : 0U);
                expected.right_or_count = 0;
            }
            EXPECT_EQ(std::bit_cast<NodeWords>(nodes[i]), std::bit_cast<NodeWords>(expected));
        }
    }
}

TEST(RendererRayTraversal, WideGroupsPreserveLeavesAndRoots) {
    auto const atlas = traversal_atlas();
    auto const binary = atlas.nodes();
    auto const wide = gpu_ray_nodes(atlas, scene::RayTraversalMethod::Wide4);
    ASSERT_EQ(wide.size(), binary.size());
    std::array<bool, 5> widths{};
    for (auto const& mesh : atlas.meshes()) {
        auto const                 root = atlas.root(*mesh);
        auto const                 end = root + mesh->nodes().size();
        std::vector<std::uint32_t> pending{root};
        auto                       next_leaf = root;
        while (!pending.empty()) {
            auto const index = pending.back();
            pending.pop_back();
            SCOPED_TRACE(index);
            auto const& node = wide[index];
            if ((node.right_or_count & ray_bvh_leaf_flag) != 0) {
                while (next_leaf < end && (binary[next_leaf].right_or_count & ray_bvh_leaf_flag) == 0) {
                    ++next_leaf;
                }
                ASSERT_LT(next_leaf, end);
                EXPECT_EQ(std::bit_cast<NodeWords>(node), std::bit_cast<NodeWords>(binary[next_leaf]));
                ++next_leaf;
                continue;
            }
            auto const count = node.right_or_count;
            ASSERT_GE(count, 2U);
            ASSERT_LE(count, 4U);
            widths[count] = true;
            EXPECT_EQ(node.left_or_first & alternate_root, index == root ? alternate_root : 0U);
            auto const base = node.left_or_first & ~alternate_root;
            ASSERT_GT(base, index);
            ASSERT_LE(base + count, end);
            for (auto i = count; i > 0; --i) {
                auto const child = base + i - 1U;
                EXPECT_LE(node.minimum.z, wide[child].minimum.z);
                EXPECT_GE(node.maximum.z, wide[child].maximum.z);
                pending.push_back(child);
            }
        }
        EXPECT_EQ(next_leaf, end);
    }
    EXPECT_TRUE(widths[2] && widths[3] && widths[4]);
}

TEST(RendererRayTraversal, BackgroundBuildDeliversResultsErrorsAndRetiresJobs) {
    using namespace std::chrono_literals;
    auto sphere = assets::primitive_mesh(assets::PrimitiveKind::Sphere);
    auto broken = std::make_shared<assets::MeshAsset>(*sphere);
    broken->indices.front() = static_cast<std::uint32_t>(broken->vertices.size());
    RayBuildQueue queue;
    auto          bad = queue.submit(broken, scene::RayBuildMethod::Median);
    auto          good = queue.submit(sphere, scene::RayBuildMethod::Morton);
    ASSERT_TRUE(bad && good);
    ASSERT_EQ(bad->result.wait_for(5s), std::future_status::ready);
    EXPECT_THROW(static_cast<void>(bad->result.get()), std::invalid_argument);
    ASSERT_EQ(good->result.wait_for(5s), std::future_status::ready);
    EXPECT_TRUE(good->ready());
    auto built = good->result.get();
    ASSERT_TRUE(built);
    EXPECT_EQ(built->build_method(), scene::RayBuildMethod::Morton);
    EXPECT_EQ(built->triangles().size() * 3, sphere->indices.size());
    auto pose = std::make_shared<assets::MeshAsset>(*sphere);
    pose->deformation_active = true;
    EXPECT_THROW(static_cast<void>(queue.submit(pose, scene::RayBuildMethod::Median)), std::invalid_argument);
    std::weak_ptr<assets::MeshAsset const> dropped;
    {
        RayBuildQueue cancel;
        auto          source = std::make_shared<assets::MeshAsset>(*sphere);
        dropped = source;
        for (auto i = 0; i < 32; ++i) {
            static_cast<void>(cancel.submit(source, scene::RayBuildMethod::BinnedSah));
        }
    }
    EXPECT_TRUE(dropped.expired());
}

TEST(RendererRayTraversalGpu, BuildersAndTraversalAgreeOnPrimaryShadowsAndPath) {
    graphics::Device device(test::use_warp(), test::validation());
    auto             resources = std::make_shared<RenderResources>(device);
    auto             world = test::world();
    world.camera.position = {0, 0, -5};
    world.lights.front().properties.direction = {.6F, .2F, -1.F};
    world.lights.front().properties.intensity = 5.F;
    world.lights.front().properties.shadows = true;
    auto wall = test::section(1);
    test::set_scale(wall, {11.F, 8.F, .3F});
    test::set_translation(wall, {0, 0, 2.F});
    auto sphere = test::section(2, assets::PrimitiveKind::Sphere);
    test::set_scale(sphere, {-1.65F, 2.5F, 1.4F});
    test::set_translation(sphere, {-1.1F, 0, 0});
    sphere.material.base_color = {.8F, .1F, .1F};
    auto moving = test::section(3, assets::PrimitiveKind::Cylinder);
    auto pose = std::make_shared<assets::MeshAsset>(*moving.mesh);
    pose->deformation_active = true;
    moving.mesh = pose;
    test::set_scale(moving, {1.5F, 1.75F, 1.5F});
    test::set_translation(moving, {.9F, .12F, 0});
    moving.material.base_color = {.08F, .3F, .82F};
    auto rejected = test::section(4, assets::PrimitiveKind::Sphere);
    rejected.material.alpha_cutoff = .5F;
    rejected.material.opacity = .2F;
    test::set_translation(rejected, {0.F, 0.F, -1.5F});
    world.sections = {wall, sphere, moving, rejected};

    constexpr std::array outputs_to_compare{Output::Normals, Output::Lighting, Output::PathReference};
    std::array<platform::LinearImage, outputs_to_compare.size()> baseline;
    std::unique_ptr<Renderer>                                    prior;
    for (auto builder : {scene::RayBuildMethod::Median, scene::RayBuildMethod::BinnedSah, scene::RayBuildMethod::Morton}) {
        for (auto traversal : {scene::RayTraversalMethod::Binary, scene::RayTraversalMethod::Stackless, scene::RayTraversalMethod::Wide4}) {
            SCOPED_TRACE(std::string(scene::ray_build_names.at(static_cast<unsigned>(builder))));
            SCOPED_TRACE(std::string(scene::ray_traversal_names.at(static_cast<unsigned>(traversal))));
            scene::RayBuildSettings const selected{builder, traversal, false};
            auto view = std::make_unique<Renderer>(device, test::shader_assets(), resources, scene::DescriptorBinding::Automatic,
                                                   RendererLifetime::WaitForIdle, scene::RayGeometryMode::SplitDeformations, selected);
            view->resize(47, 35);
            auto const update = test::publish(*view, world, true);
            EXPECT_TRUE(update.ray_blas_uploaded);
            // Staging from a different traversal can reuse all CPU trees.
            if (traversal != scene::RayTraversalMethod::Binary) {
                EXPECT_EQ(update.ray_blas_builds, 0U);
            }
            FrameOptions frame;
            frame.software_primary = true;
            frame.ray_geometry_mode = scene::RayGeometryMode::SplitDeformations;
            frame.ray_build = selected;
            frame.ambient_occlusion = false;
            frame.technique = Technique::RayTraced;
            frame.reference_samples = 1U;
            frame.reference_bounces = 2U;
            for (std::size_t i = 0; i < outputs_to_compare.size(); ++i) {
                frame.output = outputs_to_compare[i];
                view->draw(world.camera, frame);
                ASSERT_TRUE(view->frame_plan().available());
                ASSERT_EQ(view->frame_plan().effective.ray_build, selected);
                EXPECT_EQ(view->frame_plan().primary.effective, FrameProvider::SoftwarePrimary);
                auto image = view->capture_linear(frame.output);
                if (!prior) {
                    ASSERT_TRUE(std::ranges::any_of(image.pixels, [](auto sample) { return std::abs(sample) > .01F; }));
                    baseline[i] = std::move(image);
                } else {
                    test::require_close_images(
                        image, baseline[i], 3, [](float, float) { return .0002F; },
                        "Production BVHs must preserve accepted intersections and shading");
                }
            }
            prior = std::move(view);
        }
    }
}

auto make_queries() {
    std::array<Query, query_count> queries{};
    for (unsigned i = 0; i < query_count; ++i) {
        bool const reverse = (i & 1U) != 0;
        auto&      query = queries[i];
        query = {{i % 17U == 0 ? 9.F : .375F, -.25F, reverse ? 33.F : -1.F},
                 i % 7U == 0 ? 3.125F : 0.F,
                 {i % 3U == 0 ? 0.F
                  : (i & 2U)  ? -.015625F
                              : .015625F,
                  (i & 4U) ? -.0078125F : .0078125F, reverse ? -1.F : 1.F},
                 i % 11U == 0 ? .5F : 50.F};
        query.minimum = std::min(query.minimum, query.maximum);
    }
    return queries;
}

ComPtr<ID3D12RootSignature> traversal_root(graphics::Device& device) {
    std::array<D3D12_ROOT_PARAMETER, 6> parameters{};
    constexpr std::array<unsigned, 4>   registers{4, 5, 3, 117};
    for (std::size_t i = 0; i < registers.size(); ++i) {
        parameters[i].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
        parameters[i].Descriptor.ShaderRegister = registers[i];
    }
    parameters[4].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[4].Constants = {.ShaderRegister = 3, .RegisterSpace = 0, .Num32BitValues = 1};
    D3D12_DESCRIPTOR_RANGE range{};
    range.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    range.NumDescriptors = 1;
    parameters[5].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    parameters[5].DescriptorTable = {1, &range};
    D3D12_ROOT_SIGNATURE_DESC description{};
    description.NumParameters = static_cast<unsigned>(parameters.size());
    description.pParameters = parameters.data();
    ComPtr<ID3DBlob> serialized, error;
    graphics::check(D3D12SerializeRootSignature(&description, D3D_ROOT_SIGNATURE_VERSION_1, &serialized, &error),
                    "Serialize traversal test root");
    ComPtr<ID3D12RootSignature> root;
    graphics::check(
        device.native().CreateRootSignature(0, serialized->GetBufferPointer(), serialized->GetBufferSize(), IID_PPV_ARGS(&root)),
        "Create traversal test root");
    return root;
}

auto dispatch(graphics::Device& device, RayBlas const& mesh, std::span<Query const> queries) {
    auto const                 nodes = mesh.nodes();
    std::vector<std::uint32_t> parents(nodes.size(), invalid);
    for (std::uint32_t i = 0; i < nodes.size(); ++i) {
        if ((nodes[i].right_or_count & ray_bvh_leaf_flag) == 0) {
            parents[nodes[i].left_or_first] = i;
            parents[nodes[i].right_or_count] = i;
        }
    }
    std::array const         inputs{device.upload(std::as_bytes(queries)), device.upload(std::as_bytes(std::span(parents))),
                                    device.upload(std::as_bytes(mesh.triangles())), device.upload(std::as_bytes(nodes))};
    graphics::DescriptorHeap heap(device.native(), D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
                                  L"Ray traversal test");
    auto output = graphics::create_texture_2d(device.native(), query_count, 4U * modes, DXGI_FORMAT_R32G32B32A32_UINT,
                                              D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    D3D12_UNORDERED_ACCESS_VIEW_DESC view{};
    view.Format = DXGI_FORMAT_R32G32B32A32_UINT;
    view.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
    device.native().CreateUnorderedAccessView(output.Get(), nullptr, &view, heap.cpu(0));
    auto const root = traversal_root(device);
    auto const pipeline = test::compute_pipeline(device, *root.Get(), test::shader_assets() / "ValidateRayTraversal.dxil");
    auto&      list = device.begin();
    auto*      native_heap = heap.native();
    list.SetDescriptorHeaps(1, &native_heap);
    list.SetComputeRootSignature(root.Get());
    for (unsigned i = 0; i < inputs.size(); ++i) {
        list.SetComputeRootShaderResourceView(i, inputs[i]->GetGPUVirtualAddress());
    }
    list.SetComputeRoot32BitConstant(4, query_count, 0);
    list.SetComputeRootDescriptorTable(5, heap.gpu(0));
    list.SetPipelineState(pipeline.Get());
    list.Dispatch((query_count + 63U) / 64U, modes, 2U);
    device.submit(true);
    return device.read_texture_2d(*output.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
}

TEST(RendererRayTraversalGpu, MatchedQueries) {
    graphics::Device device(test::use_warp(), test::validation());
    auto const       mesh = layered_mesh();
    auto const       queries = make_queries();
    auto const       bytes = dispatch(device, *mesh, queries);
    using Pixel = std::array<std::uint32_t, 4>;
    ASSERT_EQ(bytes.size(), query_count * 4U * modes * sizeof(Pixel));
    auto const pixel = [&](unsigned index, unsigned row) { return test::read_pixel<Pixel>(bytes, index + row * query_count); };

    DirectX::XMFLOAT4X4 identity;
    DirectX::XMStoreFloat4x4(&identity, DirectX::XMMatrixIdentity());
    RayAcceleration  cpu;
    std::array const instances{RayInstanceInput{mesh, identity}};
    cpu.set_instances(instances);
    auto const octant = [&](unsigned index) {
        auto const d = queries[index].direction;
        return (d.x < 0 ? 1U : 0U) | (d.y < 0 ? 2U : 0U) | (d.z < 0 ? 4U : 0U);
    };
    std::array<unsigned, query_count> order;
    std::iota(order.begin(), order.end(), 0U);
    for (unsigned base = 0; base < query_count; base += 64U) {
        std::ranges::stable_sort(std::span(order).subspan(base, std::min(64U, query_count - base)), {}, octant);
    }

    std::array<unsigned, 2> overflow{}, expanded{}, reordered{};
    unsigned                hits = 0;
    for (unsigned i = 0; i < query_count; ++i) {
        SCOPED_TRACE(i);
        auto const& q = queries[i];
        auto const  expected = cpu.trace_nearest({q.origin, q.direction, q.minimum, q.maximum});
        auto const  nearest = pixel(i, 0U);
        EXPECT_EQ(nearest[0] != invalid, expected.has_value());
        if (expected) {
            ++hits;
            EXPECT_EQ(nearest[0], cpu.triangle(*expected).source_triangle);
            EXPECT_FLOAT_EQ(std::bit_cast<float>(nearest[1]), expected->distance);
            EXPECT_NEAR(std::bit_cast<float>(nearest[2]), expected->barycentrics.x, 1.e-6F);
            EXPECT_NEAR(std::bit_cast<float>(nearest[3]), expected->barycentrics.y, 1.e-6F);
        }
        for (unsigned any = 0; any < 2; ++any) {
            unsigned const base = 2U * modes * any;
            auto const     baseline = pixel(i, base);
            EXPECT_EQ(baseline[0] != invalid, expected.has_value());
            for (unsigned mode = 1; mode < modes; ++mode) {
                SCOPED_TRACE(mode);
                unsigned const row = base + 2U * mode;
                EXPECT_EQ(pixel(i, row), baseline);
                auto const counters = pixel(i, row + 1);
                if (mode == 1) {
                    overflow[any] += counters[0];
                } else if (mode == 3) {
                    expanded[any] += counters[2];
                } else if (mode == 4) {
                    ASSERT_LT(counters[3], query_count);
                    EXPECT_EQ(order[counters[3]], i);
                    reordered[any] += counters[3] != i ? 1U : 0U;
                }
            }
        }
    }
    EXPECT_GT(hits, 0U);
    EXPECT_LT(hits, query_count);
    for (unsigned any = 0; any < 2; ++any) {
        EXPECT_GT(overflow[any], 0U);
        EXPECT_GT(expanded[any], 0U);
        EXPECT_GT(reordered[any], 0U);
    }
}
} // namespace
