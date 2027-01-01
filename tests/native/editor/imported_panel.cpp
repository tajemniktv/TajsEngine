#include "tests/support/imported_panel.h"
#include "tests/support/environment.h"
#include "tests/support/graphics.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"
#include "editor/asset_import.h"
#include "editor/editor_project.h"
#include "editor/scene_tools.h"
#include "engine/assets/texture_product.h"
#include "engine/core/document_json.h"
#include "engine/platform/image.h"
#include "engine/scene/scene_instances.h"

#include <fstream>
#include <iostream>
#include <thread>
#include <numbers>

namespace {
using namespace tajs;
namespace fs = std::filesystem;
using test::Panel;

fs::path panel_source(fs::path const& directory, Panel variant) {
    auto const source = test::fixtures() / "rendering/Sources/Textured.gltf";
    if (variant == Panel::Original) {
        return source;
    }
    auto json = document_json::Json::parse(std::ifstream(source));
    if (variant == Panel::Reflected) {
        json["nodes"][1]["scale"] = {-1, 1, 1};
    } else {
        unsigned const index = variant == Panel::Mask ? 0 : variant == Panel::Normal ? 2 : 1;
        auto const     png = platform::encode_texture_png(panel_image(variant, index));
        std::ofstream(directory / "variant.png", std::ios::binary).write(reinterpret_cast<char const*>(png.data()), png.size());
        json["images"][index]["uri"] = "variant.png";
    }
    std::ofstream(directory / "Textured.gltf") << json.dump();
    return directory / "Textured.gltf";
}

void review_panel(editor::EditorProject& project, fs::path const& source, assets::AssetId& id) {
    auto&               session = project.session();
    auto const          generation = project.generation();
    editor::AssetImport reader;
    ASSERT_TRUE(reader.begin(session, generation, {.source = source}));
    while (!reader.ready()) {
        std::this_thread::yield();
    }
    auto               stage = session.stage_import();
    std::atomic_size_t progress{};
    auto               review = editor::write_import(stage, generation, reader, {}, nullptr, false, progress);
    ASSERT_TRUE(review.needs_choice && review.draft && review.draft->proposal);
    auto draft = std::make_shared<editor::ImportDraft>(std::move(*review.draft));
    ASSERT_FALSE(draft->proposal->review.blocked()) << draft->proposal->review.summary;
    draft->approved = true;
    auto const accepted = editor::write_import(stage, generation, reader, {}, draft, false, progress);
    id = accepted.selected;
    session.accept_import(std::move(stage));
    ASSERT_TRUE(session.is_scene(id));
}

void inspect_panel(scene::RenderWorldSnapshot const& world, Panel variant) {
    ASSERT_EQ(world.sections.size(), 2U);
    auto const& first = world.sections.front();
    auto const& second = world.sections.back();
    ASSERT_NE(first.id, second.id);
    ASSERT_NE(first.transform._41 < 0, second.transform._41 < 0);
    ASSERT_TRUE(first.mesh && first.mesh == second.mesh);
    auto const& mesh = *first.mesh;
    ASSERT_EQ(mesh.vertices.size(), 4U);
    ASSERT_EQ(mesh.indices.size(), 6U);
    // z reflection reverses triangle order and tangent sign, but leaves UV0
    // intact. Check oriented corners, independent of vertex renumbering.
    for (unsigned face = 0; face < 2; ++face) {
        std::array<unsigned, 3> corners{};
        for (unsigned i = 0; i < 3; ++i) {
            auto const& v = mesh.vertices.at(mesh.indices[3 * face + i]);
            auto const  x = v.position.x;
            auto const  y = v.position.y;
            EXPECT_FLOAT_EQ(std::abs(x), 1.F);
            EXPECT_FLOAT_EQ(std::abs(y), .85F);
            EXPECT_EQ(v.position.z, 0);
            EXPECT_EQ(v.uv.x, x > 0 ? 1 : 0);
            EXPECT_EQ(v.uv.y, y > 0 ? 0 : 1);
            EXPECT_EQ(v.normal.x, 0);
            EXPECT_EQ(v.normal.y, 0);
            EXPECT_EQ(v.normal.z, -1);
            EXPECT_EQ(v.tangent.y, 0);
            EXPECT_EQ(v.tangent.z, 0);
            EXPECT_EQ(v.tangent.x, 1);
            EXPECT_EQ(v.tangent.w, 1);
            corners[i] = y < 0 ? (x < 0 ? 0 : 1) : (x < 0 ? 3 : 2);
        }
        auto const expected = face == 0 ? std::array{0U, 2U, 1U} : std::array{0U, 3U, 2U};
        auto const zero = std::ranges::find(corners, 0U);
        ASSERT_NE(zero, corners.end());
        std::ranges::rotate(corners, zero);
        EXPECT_EQ(corners, expected);
    }
    for (auto const& section : world.sections) {
        bool const left = section.transform._41 < 0;
        EXPECT_FLOAT_EQ(section.transform._41, left ? -1.32F : 1.32F);
        EXPECT_FLOAT_EQ(section.transform._11, !left && variant == Panel::Reflected ? -1.F : 1.F);
        auto const& m = section.material;
        EXPECT_EQ(m.alpha_cutoff, .5F);
        EXPECT_FALSE(m.double_sided);
        EXPECT_EQ(m.normal_scale, 1);
        EXPECT_EQ(m.occlusion_strength, 1);
        EXPECT_EQ(m.emission.x, .16F);
        EXPECT_EQ(m.emission.y, .16F);
        EXPECT_EQ(m.emission.z, .16F);
        EXPECT_EQ(m.occlusion_texture, m.metallic_roughness_texture);
        EXPECT_EQ(m.metallic_roughness_texture.image, first.material.metallic_roughness_texture.image);
        EXPECT_EQ(m.emissive_texture.image, first.material.emissive_texture.image);
        EXPECT_EQ(m.roughness, 1);
        EXPECT_EQ(m.metallic, 1);
        EXPECT_EQ(m.normal_texture.image, first.material.normal_texture.image);
        EXPECT_EQ(m.base_color_texture.image, first.material.base_color_texture.image);
        unsigned index = 0;
        for (auto binding : {&m.base_color_texture, &m.metallic_roughness_texture, &m.normal_texture, &m.emissive_texture}) {
            ASSERT_TRUE(binding->image);
            EXPECT_EQ(binding->texcoord, 0U);
            EXPECT_TRUE(binding->generate_mips);
            EXPECT_EQ(binding->transform, assets::TextureTransform{});
            EXPECT_EQ(binding->address_u, assets::TextureAddress::Clamp);
            EXPECT_EQ(binding->address_v, assets::TextureAddress::Clamp);
            EXPECT_EQ(binding->sampling, (assets::TextureSampling{assets::TextureFilter::Linear, assets::TextureFilter::Linear,
                                                                  assets::TextureMipFilter::Linear}));
            EXPECT_EQ(binding->compression, assets::TextureCompression::None);
            auto const image = platform::decode_texture_image(binding->image->bytes());
            auto const expected = panel_image(variant, index++);
            ASSERT_EQ(image.width, expected.width);
            ASSERT_EQ(image.height, expected.height);
            ASSERT_EQ(image.pixels, expected.pixels) << index;
        }
    }
}

void reopened_panel(Panel variant, scene::RenderWorldSnapshot& result) {
    test::TestDirectory temp;
    auto const          directory = fs::absolute(temp.path());
    auto const          descriptor = directory / "Panels.tproject";
    scene::create_native_project(descriptor, "Panels");
    assets::AssetId                  id{};
    std::vector<assets::AssetId>     ids;
    std::array<scene::EntityId, 2>   placements{};
    assets::DerivedDataOptions const cache{.directory = directory / "derived"};
    auto const                       extract = [&](editor::EditorProject& project) {
        auto const& session = project.session();
        auto const* selected = session.find_scene(id);
        if (!selected || !selected->document)
            throw std::runtime_error("Imported Scene is missing after load.");
        return scene::extract_render_world(*selected->document, *session.database());
    };
    auto const cook = [&](scene::RenderWorldSnapshot const& world) {
        auto const& binding = world.sections.front().material.metallic_roughness_texture;
        return assets::cached_texture_product(binding.image->bytes(), {}, cache);
    };
    std::vector<std::uint8_t> original;
    {
        editor::EditorProject project;
        project.open(descriptor);
        ASSERT_NO_FATAL_FAILURE(review_panel(project, panel_source(directory, variant), id));
        auto& session = project.session();
        ASSERT_EQ(project.load_scene(id), id);
        auto const world = extract(project);
        ASSERT_NO_FATAL_FAILURE(inspect_panel(world, variant));
        placements = {world.sections[0].id, world.sections[1].id};
        for (auto const& record : session.database()->records()) {
            ids.push_back(record.id);
        }
        session.save_all();
        session.set_startup_scene(id);
        session.save_all();
        ASSERT_FALSE(session.dirty());
        original = cook(world).bytes;
    }
    ASSERT_GT(assets::clear_derived_data(cache), 0U);
    EXPECT_EQ(assets::derived_data_usage(cache), 0U);
    editor::EditorProject project;
    ASSERT_EQ(project.open(descriptor).level, id);
    for (auto asset : ids) {
        ASSERT_TRUE(project.session().database()->find(asset));
    }
    result = extract(project);
    ASSERT_NO_FATAL_FAILURE(inspect_panel(result, variant));
    EXPECT_EQ(result.sections[0].id, placements[0]);
    EXPECT_EQ(result.sections[1].id, placements[1]);
    EXPECT_EQ(cook(result).bytes, original);
    std::cout << std::format("variant={} scene={} placements={},{} assets={} recovered={}\n", static_cast<int>(variant),
                             assets::asset_id_string(id), placements[0], placements[1], ids.size(), original.size());
}

using namespace renderer;
double linear_code(unsigned code) { return std::pow((code / 255. + .055) / 1.055, 2.4); }

void check_panel(Renderer& view, scene::RenderWorldSnapshot const& world, Panel variant, FrameOptions frame) {
    auto const& camera = world.camera;
    view.draw(camera, frame);
    ASSERT_TRUE(test::visibility_buffer.matches(view.frame_plan()));
    ASSERT_EQ(view.frame_plan().visibility.effective, FrameProvider::RayTracedShadows);
    auto const hits = view.capture_source_hits();
    auto const normals = view.capture_linear(Output::Normals);
    auto const preview = [&](Output output) {
        frame.output = output;
        view.draw(camera, frame);
        return view.capture_linear(output);
    };
    auto const color = preview(Output::BaseColor);
    auto const metal = preview(Output::Metallic);
    double     worst = 0;
    for (auto const& row : world.sections) {
        bool const  left = row.transform._41 < 0;
        bool const  mirror = !left && variant == Panel::Reflected;
        float const x0 = left ? -2.07F : .57F;
        auto const  project = [&](float end) {
            return view.project_source(view.geometry_publication(), row.surface_key(), {x0, .5F, -1}, {x0, .5F, end});
        };
        ASSERT_EQ(project(-.05F).status, ProjectionStatus::Miss);
        auto const hit = project(.05F);
        ASSERT_EQ(hit.status, ProjectionStatus::Unique);
        EXPECT_NEAR(hit.position_m.z, 0, 1e-5);
        EXPECT_NEAR(hit.position_m.x, x0, 1e-5);
        EXPECT_NEAR(hit.position_m.y, .5F, 1e-5);
        EXPECT_EQ(hit.source_triangle, mirror ? 0U : 1U);
        EXPECT_EQ(hits.at(64 * 256 + (left ? 64 : 191)).entity, 0U);
        // At 48 px/m the panel spans 96 x 81.6 pixels. Probe the four
        // quadrants away from the seam, texel transitions and mask edges.
        for (unsigned x : left ? std::array{24U, 103U} : std::array{152U, 230U}) {
            for (unsigned y : {38U, 89U}) {
                SCOPED_TRACE(std::format("pixel {},{}", x, y));
                double u = (x + .5 - (left ? 16.64 : 143.36)) / 96;
                if (mirror)
                    u = 1 - u;
                double const v = (y + .5 - 23.2) / 81.6;
                auto const   at = y * 256 + x;
                auto const&  face = hits.at(at);
                if (variant == Panel::Mask && u < .25 && v < .25) {
                    EXPECT_EQ(face.entity, 0U);
                    continue;
                }
                ASSERT_EQ(face.entity, row.id);
                EXPECT_EQ(face.triangle, u + v > 1 ? 0U : 1U);
                // The visibility identity stores raw raster winding, before the placement sign.
                EXPECT_EQ(face.front_face, !mirror);
                auto const rgb = v < .5 ? std::array{224, 42, 33} : std::array{24, 165, 102};
                for (unsigned c = 0; c < 3; ++c)
                    EXPECT_NEAR(color.pixels.at(4 * at + c), linear_code(rgb[c]), 2. / 255);
                EXPECT_NEAR(metal.pixels.at(4 * at), (u < .5 ? 183. : 35.) / 255, 2. / 255);
                EXPECT_NEAR(normals.pixels.at(4 * at + 3), (v < .5 ? 52. : 202.) / 255, 2. / 255);
                // World N = -Z, T = +/-X. The chart sign changes with
                // reflection, so B stays -Y on both placements.
                double const     nx = (u < .5 ? 61. : -59.) * (mirror ? -1 : 1);
                double const     ny = variant == Panel::Normal ? (v < .5 ? -153. : 153.) : -1.;
                double const     nz = variant == Panel::Normal ? -195. : -247.;
                double const     length = std::hypot(nx, ny, nz);
                std::array const expected{nx / length, ny / length, nz / length};
                for (unsigned c = 0; c < 3; ++c) {
                    auto const actual = normals.pixels.at(4 * at + c);
                    worst = std::max(worst, std::abs(actual - expected[c]));
                    EXPECT_NEAR(actual, expected[c], .004);
                }
            }
        }
    }
    std::cout << std::format("panel={} max normal error={}\n", int(variant), worst);
}

void stream_panel(Renderer& view, graphics::Device& device, scene::RenderWorldSnapshot& world, FrameOptions& frame) {
    auto const& camera = world.camera;
    auto const  left = world.sections.front().transform._41 < 0;
    auto const  receiver = world.sections[left ? 0 : 1].id;
    auto const  other = world.sections[left ? 1 : 0].id;
    frame.shadow_receiver = ShadowReceiverRequest{21, 38, 0};
    // Camera-only rows must displace BOTH demand rows. Moving by one
    // would leave a stale lookup on the other copy of this same panel.
    for (unsigned id : {11U, 12U}) {
        auto hidden = test::section(id);
        hidden.readers = {true, false, false};
        test::set_translation(hidden, {-float(id), 0, 0});
        hidden.bounds = test::bounds(hidden);
        world.sections.push_back(hidden);
    }
    world.bounds = {{-13, -1, -1}, {3, 1, 1}};
    view.set_interactive_world(world, frame);
    auto const& stats = view.material_mips();
    auto const  inspect = [&](unsigned request, unsigned base, unsigned pending) {
        auto const textures = view.footprints().textures;
        auto const t = std::ranges::find_if(textures, [](auto const& tex) { return tex.stream.has_value(); });
        ASSERT_NE(t, textures.end());
        std::cout << std::format(
            "slot={} w={} levels={} pins={} shared={} demand={} merged={} admitted={} base={} pending={} uploaded={} copied={} reused={} fence={}\n",
            t->slot, t->width, t->levels, stats.pinned, stats.shared, t->stream->requested, stats.merged_mip, t->stream->admitted,
            t->stream->resident, stats.pending, stats.uploaded_bytes, stats.copied_bytes, stats.reused_bytes, device.last_submission());
        EXPECT_EQ(stats.streamed, 1U);
        EXPECT_EQ(stats.shared, 0U);
        EXPECT_EQ(stats.pinned, 3U);
        for (auto reason : {MaterialMipPin::Coverage, MaterialMipPin::Binding, MaterialMipPin::CompleteTail})
            EXPECT_EQ(stats.pin_counts.at(static_cast<unsigned>(reason)), 1U);
        EXPECT_EQ(t->stream->requested, request);
        EXPECT_EQ(stats.merged_mip, request);
        EXPECT_EQ(t->stream->admitted, request);
        EXPECT_EQ(t->stream->resident, base);
        EXPECT_EQ(t->width >> t->first_mip, 129U >> base);
        EXPECT_EQ(t->height >> t->first_mip, 32U >> base);
        EXPECT_EQ(t->levels, 8U - base);
        EXPECT_EQ(stats.pending, pending);
        if (!pending)
            EXPECT_EQ(stats.pending_bytes, 0U);
    };
    auto const selection = [&](editor::PickWorld const& input, float depth) {
        for (auto x : {21U, 152U}) {
            DirectX::XMFLOAT3 point{};
            EXPECT_EQ(editor::pick_object(input, camera, float(x), 38, 256, 128, nullptr, &point), x == 21 ? receiver : other);
            EXPECT_NEAR(point.z, depth, .0001F);
        }
        for (auto x : {64U, 191U}) {
            EXPECT_EQ(editor::pick_object(input, camera, float(x), 64, 256, 128), 0U);
        }
    };
    auto const draw = [&](unsigned base) {
        selection(world, 0);
        view.draw(camera, frame);
        ASSERT_TRUE(test::visibility_buffer.matches(view.frame_plan()));
        ASSERT_EQ(view.frame_plan().visibility.effective, FrameProvider::RayTracedShadows);
        EXPECT_EQ(view.frame_plan().visibility.fallback, FrameFallback::None);
        EXPECT_EQ(view.frame_plan().primary.fallback, FrameFallback::None);
        ASSERT_NO_FATAL_FAILURE(inspect(0, base, base));
        auto const hits = view.capture_source_hits();
        EXPECT_EQ(hits.at(38 * 256 + 21).entity, receiver);
        EXPECT_EQ(hits.at(38 * 256 + 152).entity, other);
        EXPECT_EQ(hits.at(64 * 256 + 64).entity, 0U);
        EXPECT_EQ(hits.at(64 * 256 + 191).entity, 0U);
        auto const shadow = view.shadow_receiver(*frame.shadow_receiver);
        ASSERT_TRUE(shadow && shadow->receiver);
        EXPECT_EQ(shadow->receiver->entity, receiver);
        EXPECT_EQ(shadow->source, ReceiverSource::Ray);
        EXPECT_EQ(shadow->sample.visibility, 1.F);
        // lambda=log2(129/96). With mip zero absent, only the bilinear
        // sample from level one survives. Both responses must recover.
        auto const image = view.capture_linear(Output::Normals);
        for (unsigned x : {17U, 21U}) {
            double const expected = x == 17 ? (base ? 112.2533 : 99.5547) : (base ? 52.36 : 36.0889);
            double const actual = 255. * image.pixels.at(4 * (38 * 256 + x) + 3);
            std::cout << std::format("x={} base={} expected={} roughness={}\n", x, base, expected, actual);
            EXPECT_NEAR(actual, expected, 2.);
        }
    };
    view.prepare(camera, frame);
    ASSERT_NO_FATAL_FAILURE(inspect(0, 1, 1));
    device.wait_idle();
    ASSERT_NO_FATAL_FAILURE(draw(0));
    auto const before = stats;
    auto       away = camera;
    away.position.x = 10;
    view.prepare(away, frame);
    ASSERT_NO_FATAL_FAILURE(inspect(1, 1, 0));
    std::ranges::rotate(world.sections, world.sections.begin() + 2);
    auto const shifted = view.set_interactive_world(world, frame);
    std::cout << std::format("remap={} instances={} tlas={} blas={} bindings={} textures={}\n", shifted.ray_surface_row_upload_bytes,
                             shifted.ray_instance_upload_bytes, shifted.ray_tlas_upload_bytes, shifted.ray_blas_builds,
                             shifted.material_bindings_generated, shifted.texture_uploads);
    EXPECT_FALSE(shifted.ray_tlas_rebuilt || shifted.ray_tlas_refitted || shifted.ray_blas_uploaded);
    EXPECT_EQ(shifted.ray_blas_builds + shifted.ray_blas_refits, 0U);
    EXPECT_EQ(shifted.ray_tlas_upload_bytes + shifted.ray_instance_upload_bytes, 0U);
    EXPECT_EQ(shifted.ray_surface_row_upload_bytes, 2 * sizeof(unsigned));
    EXPECT_EQ(shifted.material_bindings_generated + shifted.texture_uploads, 0U);
    ASSERT_NO_FATAL_FAILURE(draw(1));
    ASSERT_NO_FATAL_FAILURE(draw(0));
    EXPECT_EQ(stats.uploaded_bytes - before.uploaded_bytes, 16512U);
    EXPECT_EQ(stats.copied_bytes + stats.reused_bytes - before.copied_bytes - before.reused_bytes, 5468U);

    // Recess both reopened placements after camera repacking and mip recovery.
    // The imported normals face -Z. R=51 and half a metre put the surface
    // at +.4 m. Reverting the edit must also work before the next draw.
    auto       edited = world;
    auto const height = test::texel({51, 0, 0, 255});
    for (auto& row : edited.sections) {
        if (row.id != receiver && row.id != other) {
            continue;
        }
        auto& m = row.material;
        m.bump_texture.image = height;
        m.bump_texture.color_space = assets::TextureColorSpace::Linear;
        m.bump_scale = .5F;
        m.recessed_displacement = true;
        m.displacement_steps = 2;
    }
    selection(edited, .4F);
    view.set_interactive_world(edited, frame);
    ASSERT_EQ(view.mesh_displacement().displaced_sections, 2U);
    EXPECT_EQ(view.mesh_displacement().displaced_triangles, 64U);
    view.draw(camera, frame);
    ASSERT_TRUE(test::visibility_buffer.matches(view.frame_plan()));
    ASSERT_EQ(view.frame_plan().visibility.effective, FrameProvider::RayTracedShadows);
    auto const shadow = view.shadow_receiver(*frame.shadow_receiver);
    ASSERT_TRUE(shadow && shadow->receiver);
    EXPECT_EQ(shadow->receiver->entity, receiver);
    EXPECT_EQ(shadow->source, ReceiverSource::Ray);
    EXPECT_NEAR(shadow->sample.position_m.z, .4F, .0001F);
    selection({edited, view.displacement_products()}, .4F);
    selection({world, view.displacement_products()}, 0);
}

// Isolate diffuse scattering on the same strong-Y surface. A white
// directional light from -Y,-Z makes a bitangent reversal exchange the
// two responses. No ambient term, specular lobe or emissive texel here.
void check_diffuse(Renderer& view, scene::RenderWorldSnapshot& world, FrameOptions frame) {
    for (auto& row : world.sections)
        row.material.metallic = row.material.specular_factor = 0;
    auto& light = world.lights.front().properties;
    light.color = {1, 1, 1};
    light.intensity = 1;
    light.direction = {0, -.6F, -.8F};
    world.environment.strength = 0;
    frame.environment_lighting = false;
    view.set_interactive_world(world, frame);
    for (auto const& provider : test::primary_cases) {
        provider.apply(frame);
        view.draw(world.camera, frame);
        ASSERT_TRUE(provider.matches(view.frame_plan()));
        ASSERT_EQ(view.frame_plan().visibility.effective, FrameProvider::RayTracedShadows);
        auto const output = view.capture_linear();
        double     worst = 0;
        for (unsigned y : {38U, 89U}) {
            double const cosine = (.8 * 195 + (y == 38 ? .6 : -.6) * 153) / std::hypot(61., 153., 195.);
            auto const   rgb = y == 38 ? std::array{224, 42, 33} : std::array{24, 165, 102};
            for (unsigned c = 0; c < 3; ++c) {
                auto const expected = linear_code(rgb[c]) * cosine / std::numbers::pi;
                auto const actual = output.pixels.at(4 * (256 * y + 24) + c);
                worst = std::max(worst, std::abs(actual - expected));
                EXPECT_NEAR(actual, expected, .0005) << provider.label << " y=" << y << " channel=" << c;
            }
        }
        std::cout << std::format("{} diffuse max error={}\n", provider.label, worst);
    }
}

void exercise_panel(Panel variant, graphics::Device& device) {
    scene::RenderWorldSnapshot world;
    ASSERT_NO_FATAL_FAILURE(reopened_panel(variant, world));
    auto& camera = world.camera;
    camera = {};
    camera.position = {0, 0, -6};
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = 256.F / 48;
    camera.orthographic_height_m = 128.F / 48;
    world.lights = test::world().lights;
    world.lights.front().properties.shadows = true;
    Renderer view(device, test::shader_assets());
    view.resize(256, 128);
    FrameOptions frame{.technique = Technique::RayTraced, .ambient_occlusion = false, .capture_guides = true};
    frame.ray_build.asynchronous = false;
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.specular_indirect = scene::SpecularIndirect::Off;
    frame.material_mip_upload_kib = 64;
    if (variant == Panel::Odd) {
        stream_panel(view, device, world, frame);
        return;
    }
    view.set_interactive_world(world, frame);
    ASSERT_NO_FATAL_FAILURE(check_panel(view, world, variant, frame));
    if (variant == Panel::Normal)
        check_diffuse(view, world, frame);
    if (variant == Panel::Mask) {
        for (float opacity : {.5F, .49F}) {
            for (auto& row : world.sections)
                row.material.opacity = opacity;
            view.set_interactive_world(world, frame);
            view.draw(camera, frame);
            auto const hits = view.capture_source_hits();
            for (auto const& row : world.sections) {
                unsigned const x = row.transform._41 < 0 ? 24 : 152;
                EXPECT_EQ(hits.at(89 * 256 + x).entity, opacity == .5F ? row.id : 0U);
                EXPECT_EQ(hits.at(38 * 256 + x).entity, 0U);
            }
        }
    }
}
}

TEST(EditorImportedPanelGpu, ReviewedSourceSurvivesReopen) {
    tajs::graphics::Device device(tajs::test::validation());
    for (auto variant : {Panel::Original, Panel::Mask, Panel::Normal, Panel::Occlusion, Panel::Reflected, Panel::Odd}) {
        SCOPED_TRACE(static_cast<int>(variant));
        ASSERT_NO_FATAL_FAILURE(exercise_panel(variant, device));
    }
}
