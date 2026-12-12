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
    auto const [binary, binary_roots] = gpu_ray_nodes(atlas, scene::RayTraversalMethod::Binary);
    auto const [nodes, stackless_roots] = gpu_ray_nodes(atlas, scene::RayTraversalMethod::Stackless);
    ASSERT_EQ(nodes.size(), binary.size());
    ASSERT_TRUE(std::ranges::equal(std::as_bytes(std::span(binary)), std::as_bytes(atlas.nodes())));
    for (auto const& mesh : atlas.meshes()) {
        auto const root = atlas.root(*mesh);
        EXPECT_EQ(binary_roots.at(root), root);
        EXPECT_EQ(stackless_roots.at(root), root);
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
    auto const [wide, roots] = gpu_ray_nodes(atlas, scene::RayTraversalMethod::Wide4);
    ASSERT_LT(wide.size(), binary.size());
    ASSERT_EQ(roots.size(), atlas.meshes().size());
    std::uint32_t       cursor = 0;
    std::array<bool, 5> widths{};
    for (auto const& mesh : atlas.meshes()) {
        auto const source = atlas.root(*mesh);
        auto const root = roots.at(source);
        ASSERT_EQ(root, cursor);
        ++cursor;
        auto const                 end = source + mesh->nodes().size();
        std::vector<std::uint32_t> pending{root};
        auto                       next_leaf = source;
        while (!pending.empty()) {
            auto const index = pending.back();
            pending.pop_back();
            SCOPED_TRACE(index);
            ASSERT_LT(index, wide.size());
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
            ASSERT_EQ(base, cursor);
            ASSERT_LE(base + count, wide.size());
            cursor += count;
            for (auto i = count; i > 0; --i) {
                auto const child = base + i - 1U;
                EXPECT_LE(node.minimum.z, wide[child].minimum.z);
                EXPECT_GE(node.maximum.z, wide[child].maximum.z);
                pending.push_back(child);
            }
        }
        EXPECT_EQ(next_leaf, end);
    }
    EXPECT_EQ(cursor, wide.size());
    EXPECT_TRUE(widths[2] && widths[3] && widths[4]);
}

TEST(RendererRayTraversal, CompressedGroupsEncloseEveryOriginalLeaf) {
    auto const              sphere = assets::primitive_mesh(assets::PrimitiveKind::Sphere);
    std::array const        meshes{layered_mesh(9), build_ray_blas(sphere->vertices, sphere->indices, {}, scene::RayBuildMethod::BinnedSah),
                                   layered_mesh(107, scene::RayBuildMethod::Morton)};
    PackedRayGeometry const atlas(meshes);
    auto const [nodes, roots] = gpu_ray_nodes(atlas, scene::RayTraversalMethod::Compressed8);
    ASSERT_LT(nodes.size(), atlas.nodes().size());
    ASSERT_EQ(roots.size(), atlas.meshes().size());
    std::uint32_t cursor = 0;

    // Intersect all ancestor envelopes along each path. The result must
    // still enclose the exact binary leaf, even after multiple decodes.
    using Coordinates = std::array<float, 3>;
    struct Work {
        std::uint32_t reference;
        Coordinates   low, high;
    };
    bool full_group = false;
    bool nested = false;
    for (auto const& mesh : atlas.meshes()) {
        auto const source = atlas.root(*mesh);
        auto const root = roots.at(source);
        ASSERT_EQ(root, cursor);
        ASSERT_LT(root, nodes.size());
        ++cursor;
        auto const end = source + mesh->nodes().size();
        ASSERT_EQ(gpu_ray_traversal(nodes[root]), scene::RayTraversalMethod::Compressed8);
        ASSERT_EQ(nodes[root].left_or_first, alternate_root | (root + 1U));
        ASSERT_EQ(nodes[root].right_or_count, 8U);
        std::vector<Work> pending{
            {root + 1U, std::bit_cast<Coordinates>(nodes[root].minimum), std::bit_cast<Coordinates>(nodes[root].maximum)}};
        auto next_leaf = source;
        while (!pending.empty()) {
            auto const item = pending.back();
            pending.pop_back();
            auto const ref = item.reference;
            SCOPED_TRACE(ref);
            if ((ref & ray_bvh_leaf_flag) != 0) {
                while (next_leaf < end && (atlas.nodes()[next_leaf].right_or_count & ray_bvh_leaf_flag) == 0) {
                    ++next_leaf;
                }
                ASSERT_LT(next_leaf, end);
                auto const& expected = atlas.nodes()[next_leaf++];
                EXPECT_EQ(ref & 0x1fff'ffffU, expected.left_or_first);
                EXPECT_EQ(1U + ((ref >> 29U) & 3U), expected.right_or_count & ~ray_bvh_leaf_flag);
                auto const low = std::bit_cast<Coordinates>(expected.minimum);
                auto const high = std::bit_cast<Coordinates>(expected.maximum);
                for (unsigned axis = 0; axis < 3; ++axis) {
                    EXPECT_LE(item.low[axis], low[axis]);
                    EXPECT_GE(item.high[axis], high[axis]);
                }
                continue;
            }

            ASSERT_EQ(ref, cursor);
            ASSERT_LE(ref + 3U, nodes.size());
            cursor += 3U;
            auto const words = std::bit_cast<std::array<std::uint32_t, 24>>(std::array{nodes[ref], nodes[ref + 1U], nodes[ref + 2U]});
            auto const count = words[3] >> 24U;
            ASSERT_GE(count, 2U);
            ASSERT_LE(count, 8U);
            full_group = full_group || count == 8U;
            nested = nested || ref != root + 1U;
            for (auto remaining = count; remaining != 0U; --remaining) {
                auto const slot = remaining - 1U;
                auto       child = item;
                child.reference = words[16U + slot];
                ASSERT_GE(child.reference, ref + 3U);
                for (unsigned axis = 0; axis < 3; ++axis) {
                    float const origin = std::bit_cast<float>(words[axis]);
                    float const scale = std::bit_cast<float>(((words[3] >> (8U * axis)) & 255U) << 23U);
                    ASSERT_GT(scale, 0.F);
                    auto const decode = [&](unsigned plane) {
                        auto const bytes = words[4U + 4U * axis + plane + slot / 4U];
                        return origin + scale * static_cast<float>((bytes >> (8U * (slot % 4U))) & 255U);
                    };
                    child.low[axis] = std::max(item.low[axis], decode(0));
                    child.high[axis] = std::min(item.high[axis], decode(2));
                }
                pending.push_back(child);
            }
        }
        EXPECT_EQ(next_leaf, end);
    }
    EXPECT_EQ(cursor, nodes.size());
    EXPECT_TRUE(full_group && nested);
}

TEST(RendererRayTraversal, CompressionFallbackIsLocalToEachMesh) {
    // These finite endpoints span more than any safe 8-bit power-of-two grid.
    auto const                 limit = std::numeric_limits<float>::max();
    std::array const           vertices{assets::MeshVertex{.position = {-limit, 0, 0}}, assets::MeshVertex{.position = {limit, 0, 0}},
                                        assets::MeshVertex{.position = {0, 1, 0}}};
    std::vector<std::uint32_t> indices;
    for (auto i = 0; i < 16; ++i) {
        indices.insert(indices.end(), {0U, 1U, 2U});
    }
    std::array const meshes{layered_mesh(128), layered_mesh(1), layered_mesh(8), build_ray_blas(vertices, indices), layered_mesh(64)};
    PackedRayGeometry const atlas(meshes);
    auto const [nodes, roots] = gpu_ray_nodes(atlas, scene::RayTraversalMethod::Compressed8);
    ASSERT_LT(nodes.size(), atlas.nodes().size());
    for (auto const& mesh : meshes) {
        auto const source = atlas.root(*mesh);
        auto const root = roots.at(source);
        ASSERT_LT(root, nodes.size());
        if (mesh == meshes.front() || mesh == meshes.back()) {
            EXPECT_EQ(gpu_ray_traversal(nodes[root]), scene::RayTraversalMethod::Compressed8);
        } else {
            ASSERT_LT(root, source);
            EXPECT_EQ(gpu_ray_traversal(nodes[root]), scene::RayTraversalMethod::Binary);
            auto const size = mesh->nodes().size();
            ASSERT_LE(root + size, nodes.size());
            EXPECT_EQ(root + size, roots.at(source + static_cast<std::uint32_t>(size)));
            for (std::size_t i = 0; i < size; ++i) {
                auto expected = atlas.nodes()[source + i];
                if ((expected.right_or_count & ray_bvh_leaf_flag) == 0U) {
                    expected.left_or_first = root + mesh->nodes()[i].left_or_first;
                    expected.right_or_count = root + mesh->nodes()[i].right_or_count;
                }
                EXPECT_EQ(std::bit_cast<NodeWords>(nodes[root + i]), std::bit_cast<NodeWords>(expected));
            }
        }
    }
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
    for (bool split : {false, true}) {
        SCOPED_TRACE(split ? "split attributes" : "interleaved attributes");
        for (auto builder : {scene::RayBuildMethod::Median, scene::RayBuildMethod::BinnedSah, scene::RayBuildMethod::Morton}) {
            std::size_t binary_bytes = 0;
            for (auto traversal : {scene::RayTraversalMethod::Binary, scene::RayTraversalMethod::Stackless,
                                   scene::RayTraversalMethod::Wide4, scene::RayTraversalMethod::Compressed8}) {
                SCOPED_TRACE(std::string(scene::ray_build_names.at(static_cast<unsigned>(builder))));
                SCOPED_TRACE(std::string(scene::ray_traversal_names.at(static_cast<unsigned>(traversal))));
                scene::RayBuildSettings const selected{builder, traversal, false, builder, 50, split};
                auto                          effective = selected;
                effective.split_triangles &= device.capabilities().resource_binding >= D3D12_RESOURCE_BINDING_TIER_2;
                auto view = std::make_unique<Renderer>(device, test::shader_assets(), resources, scene::DescriptorBinding::Automatic,
                                                       RendererLifetime::WaitForIdle, scene::RayGeometryMode::SplitDeformations, selected);
                view->resize(47, 35);
                auto const update = test::publish(*view, world, true);
                EXPECT_TRUE(update.ray_blas_uploaded);
                EXPECT_GT(update.ray_atlas_node_bytes, 0U);
                EXPECT_GT(update.ray_atlas_triangle_bytes, 0U);
                EXPECT_GE(update.ray_atlas_meshes, 3U);
                if (traversal == scene::RayTraversalMethod::Binary) {
                    binary_bytes = update.ray_atlas_node_bytes;
                } else if (traversal == scene::RayTraversalMethod::Stackless) {
                    EXPECT_EQ(update.ray_atlas_node_bytes, binary_bytes);
                } else {
                    EXPECT_LT(update.ray_atlas_node_bytes, binary_bytes);
                }
                if (traversal == scene::RayTraversalMethod::Compressed8) {
                    // Both the mirrored sphere and the posed cylinder should use
                    // compressed groups. An all-binary fallback cannot pass.
                    EXPECT_GE(update.ray_atlas_meshes - update.ray_atlas_single_leaves - update.ray_atlas_binary_fallbacks, 2U);
                } else {
                    EXPECT_EQ(update.ray_atlas_binary_fallbacks, 0U);
                }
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
                    ASSERT_EQ(view->frame_plan().effective.ray_build, effective);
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
