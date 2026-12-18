#include "tests/support/graphics.h"
#include "tests/support/render_fixture.h"
#include "engine/assets/mesh_displacement.h"
#include "engine/platform/pfm_image.h"
#include "engine/renderer/geometry/mesh_displacement.h"
#include "engine/renderer/geometry/geometry_contract.h"

#include <cmath>

namespace {
using namespace tajs;
using test::require;

scene::EvaluatedStaticMeshSection sheet(bool ramp) {
    auto mesh = std::make_shared<assets::MeshAsset>();
    mesh->min = {-1, -1, 0};
    mesh->max = {1, 1, 0};
    mesh->texcoord_mask = 3;
    mesh->vertices = {{{-1, -1, 0}, {0, 0, -1}, {}, {1, 0, 0, -1}, {0, 0}},
                      {{1, -1, 0}, {0, 0, -1}, {}, {1, 0, 0, -1}, {1, 0}},
                      {{-1, 1, 0}, {0, 0, -1}, {}, {1, 0, 0, -1}, {0, 1}},
                      {{1, 1, 0}, {0, 0, -1}, {}, {1, 0, 0, -1}, {1, 1}}};
    mesh->indices = {0, 2, 1, 1, 2, 3};
    auto row = test::section(89);
    row.mesh = mesh;
    row.material.double_sided = true;
    auto image = std::make_shared<assets::ImageAsset>();
    image->encoded = platform::encode_pfm({.width = 2, .height = 1, .pixels = {ramp ? 0.F : 1.F, 0, 0, 1, 1, 0, 0, 1}});
    row.material.bump_texture = {
        .image = image, .texcoord = 1, .address_u = assets::TextureAddress::Clamp, .transform = {.offset = {.25F, 0}, .scale = {.5F, 1}}};
    row.material.bump_scale = .5F;
    row.material.displacement_steps = 3;
    row.bounds = test::bounds(row);
    return row;
}

TEST(RendererMeshDisplacement, HeightInWorldMetres) {
    auto row = sheet(true);
    EXPECT_FALSE(renderer::geometry_contract(row).exact_rays);
    test::set_scale(row, {2, 3, 4});
    row.bounds = test::bounds(row);
    auto world = test::world();
    world.sections = {row, row};
    test::set_translation(world.sections[1], {2, 0, -3});
    renderer::MeshDisplacementCache cache;
    auto                            first = world;
    auto const                      status = cache.apply(first);
    require(status.requested_sections == 2 && status.displaced_sections == 2 && status.source_triangles == 4 &&
                status.displaced_triangles == 256 && status.derived_bytes > 0,
            "Incorrect subdivision workload.");
    auto const& displaced = first.sections[0];
    auto const  contract = renderer::geometry_contract(displaced);
    EXPECT_EQ(contract.producer, "displaced");
    EXPECT_EQ(contract.bounds, "tessellated_mesh");
    EXPECT_TRUE(contract.exact_rays);
    require(displaced.mesh == first.sections[1].mesh && displaced.mesh != row.mesh && displaced.mesh->vertices.size() == 81,
            "Shared edges and translated instances must reuse displacement vertices.");
    require(!displaced.material.bump_texture.image && row.material.bump_texture.image && first.bounds.min.z <= -3.5F,
            "Height should affect published geometry once and expand world bounds.");
    for (auto const& vertex : displaced.mesh->vertices) {
        float const expected = -.5F * vertex.uv1.x;
        require(std::abs(4 * vertex.position.z - expected) < 1e-5F && std::abs(vertex.normal.x / vertex.normal.z - .0625F) < 1e-5F,
                "Transformed UV1 ramp disagrees with the analytic plane or its normal.");
        require(vertex.tangent.w == -1 && std::abs(vertex.normal.x * vertex.tangent.x + vertex.normal.z * vertex.tangent.z) < 1e-5F,
                "Displacement must preserve handedness and an orthogonal shading frame.");
    }
    auto next = world;
    cache.apply(next);
    require(next.sections.front().mesh == displaced.mesh, "Unchanged material and placement must reuse the publication.");
    world.sections.front().material.bump_scale = -.5F;
    cache.apply(world);
    require(world.sections.front().mesh != displaced.mesh && world.sections.front().bounds.max.z >= .5F,
            "Signed height changes must invalidate only matching geometry.");
    auto const& binding = row.material.bump_texture;
    require(!assets::build_displaced_mesh(*row.mesh, binding, 1, 3, row.transform, 1) &&
                !assets::build_displaced_mesh(*row.mesh, binding, 1, 7, row.transform, 1U << 20U),
            "Geometry generation must respect byte and subdivision caps.");
}

TEST(RendererMeshDisplacementGpu, RayAndRasterAgreeWithShiftedPlane) {
    graphics::Device   device(test::validation());
    renderer::Renderer viewer(device, test::shader_assets());
    viewer.resize(113, 97);
    auto world = test::world();
    world.camera.position = {0, 0, -3};
    auto row = sheet(false);
    world.sections = {row};
    static_cast<void>(test::publish(viewer, world, true));
    renderer::FrameOptions options;
    options.output = renderer::Output::SurfaceId;
    viewer.draw(world.camera, options);
    auto const generated = viewer.capture_surface_ids().pixels;
    require(std::ranges::find(generated, row.id) != generated.end(), "Missing displaced raster coverage.");
    using Status = renderer::ShadowSegmentStatus;
    require(viewer.trace_shadow_segment({.13F, .07F, -.7F}, {.13F, .07F, -.3F}).status == Status::Blocked &&
                viewer.trace_shadow_segment({.13F, .07F, -.2F}, {.13F, .07F, .2F}).status == Status::Clear,
            "Rays must intersect the displaced plane and miss its former location.");
    row.material.displacement_steps = 0;
    row.material.bump_texture = {};
    test::set_translation(row, {0, 0, -.5F});
    world.sections = {row};
    static_cast<void>(test::publish(viewer, world, true));
    viewer.draw(world.camera, options);
    require(viewer.capture_surface_ids().pixels == generated, "Raster silhouette differs from analytic plane.");
    device.wait_idle();
}
} // namespace
