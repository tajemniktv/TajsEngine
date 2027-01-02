#include "tests/support/imported_panel.h"
#include "tests/support/environment.h"
#include "tests/support/graphics.h"
#include "tests/support/path_inspection.h"
#include "tests/support/primary_cases.h"
#include "tests/support/render_fixture.h"
#include "tests/support/tm1_specular.h"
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

// The panel spans 96 x 81.6 pixels. Both x intervals lie entirely in
// the first four source columns. Even with path jitter, y=38 reaches
// at most .05 alpha in the asymmetric hole and y=89 stays opaque.
// All four pixels are inside triangle 1. The gap at x=128 is empty.
struct PanelProbe {
    unsigned              x, y;
    scene::EntityId       id;
    unsigned              primitive, row;
    float                 z;
    std::array<double, 3> base;

    unsigned pixel() const { return y * 256 + x; }
};
using PanelProbes = std::array<PanelProbe, 5>;

void check_panel_inputs(Renderer& view, scene::Camera const& camera, PanelProbes const& probes) {
    for (auto provider : test::primary_cases) {
        SCOPED_TRACE(provider.label);
        auto const capture = [&](Output output) {
            FrameOptions frame = geometry_fixture_options(output);
            provider.apply(frame);
            view.draw(camera, frame);
            EXPECT_TRUE(provider.matches(view.frame_plan()) && view.frame_plan().fallback_reasons().empty());
            return view.capture_linear(output);
        };
        auto const faces = capture(Output::TriangleIdentity);
        auto const ids = view.capture_surface_ids();
        auto const position = capture(Output::WorldPosition);
        auto const base = capture(Output::BaseColor);
        auto const metal = capture(Output::Metallic);
        auto const normals = capture(Output::Normals);
        for (auto const& p : probes) {
            SCOPED_TRACE(p.pixel());
            auto const at = p.pixel() * 4;
            ASSERT_EQ(ids.pixels.at(p.pixel()), p.id);
            ASSERT_EQ(faces.pixels.at(at), p.row);
            if (!p.id)
                continue;
            EXPECT_EQ(faces.pixels.at(at + 1), 1.F);
            EXPECT_EQ(faces.pixels.at(at + 2), 0.F);
            EXPECT_NEAR(position.pixels.at(at), (p.x + .5 - 128) / 48, .0001);
            EXPECT_NEAR(position.pixels.at(at + 1), (63.5 - p.y) / 48, .0001);
            EXPECT_NEAR(position.pixels.at(at + 2), p.z, .0001);
            // The guide stores a half-float vector. Bound its length by
            // one step below unity and check direction independently.
            auto const length = std::hypot(normals.pixels.at(at), normals.pixels.at(at + 1), normals.pixels.at(at + 2));
            ASSERT_NEAR(length, 1., 1. / 2048);
            for (unsigned c = 0; c < 3; ++c) {
                EXPECT_NEAR(base.pixels.at(at + c), p.base[c], .001);
                EXPECT_NEAR(normals.pixels.at(at + c) / length, c == 2 ? -1. : 0., .0001);
            }
            EXPECT_EQ(metal.pixels.at(at), 0.F);
            EXPECT_EQ(normals.pixels.at(at + 3), .5F);
        }
    }
}

FrameOptions panel_frame() {
    FrameOptions frame{.technique = Technique::Off, .ambient_occlusion = false, .specular_indirect = scene::SpecularIndirect::Off};
    frame.diffuse_indirect = scene::DiffuseIndirect::Off;
    frame.environment_lighting = frame.visible_background = frame.surface_emission = false;
    frame.participating_media = frame.transmission = false;
    frame.reference_bounces = frame.reference_samples = 1;
    return frame;
}

// Independent sample-zero offsets from pixel-sample sequence v1, seed 0.
// The raster projection instead moves the image down by 1/6 pixel.
std::array<double, 2> camera_offset(unsigned x, unsigned y, bool software) {
    if (!software)
        return {.5, 1. / 3};
    if (x == 24)
        return y == 89 ? std::array{.34772146, .98280120} : std::array{.97877812, .92263329};
    if (x == 152)
        return y == 89 ? std::array{.90119654, .85161608} : std::array{.12539786, .70220041};
    if (x == 17 && y == 38)
        return {.43729377, .88782275};
    if (x == 21 && y == 38)
        return {.22654277, .77392673};
    throw std::invalid_argument("No independent sample for this probe.");
}

void inspect_path(Renderer& view, scene::Camera const& camera, FrameOptions frame, PanelProbe const& p,
                  platform::LinearImage const& ordinary, PathSampleInspection& hit) {
    auto const previous = view.latest_completed_frame();
    frame.path_pixel = std::array{p.x, p.y};
    // A synchronous replay can retain the finished image, even across a
    // shader change. Require a fresh sample from the requested evaluator.
    view.reset_surface_history();
    view.draw(camera, frame);
    auto const completed = view.latest_completed_frame();
    ASSERT_TRUE(completed && completed->frame_id == view.last_recorded_frame_id());
    ASSERT_EQ(completed->scene_revision, previous->scene_revision);
    ASSERT_EQ(completed->path_samples_generated, 1U);
    ASSERT_EQ(completed->path_sample_begin, 0U);
    ASSERT_EQ(completed->plan.effective.path_wavefront, frame.path_wavefront);
    ASSERT_EQ(completed->plan.primary.effective, previous->plan.primary.effective);
    ASSERT_FALSE(completed->ray_counters.instrumented);
    if (frame.path_wavefront) {
        ASSERT_TRUE(std::ranges::contains(completed->path_kernels, "PathShade-compressed8-inspect.dxil"));
    } else {
        ASSERT_TRUE(completed->shader_variant().ends_with("-inspect.dxil"));
    }
    ASSERT_TRUE(completed->path_inspection);
    hit = *completed->path_inspection;
    ASSERT_EQ(hit.pixel, *frame.path_pixel);
    EXPECT_EQ(hit.sample, 0U);
    auto const inspected = view.capture_linear();
    test::check_path_sample(*completed, inspected);
    for (unsigned c = 0; c < 3; ++c) {
        auto const index = 4 * p.pixel() + c;
        auto const value = ordinary.pixels.at(index);
        EXPECT_NEAR(inspected.pixels.at(index), value, value == 0 ? 0 : .002 * std::abs(value) + 1e-6);
    }
    ASSERT_EQ(hit.state, p.id ? PathSampleInspection::State::Hit : PathSampleInspection::State::Miss);
    if (!p.id)
        return;
    bool const software = frame.software_primary();
    EXPECT_EQ(hit.row + 1, p.row);
    EXPECT_EQ(hit.raster, !software);
    EXPECT_EQ(hit.front_face, 1U);
    EXPECT_EQ(hit.source_triangle, software ? 1U : ~0U);
    auto const [dx, dy] = camera_offset(p.x, p.y, software);
    double const wx = camera.position.x + (p.x + dx - 128) * camera.orthographic_width_m / 256;
    double const wy = camera.position.y + (64. - p.y - dy) * camera.orthographic_height_m / 128;
    EXPECT_NEAR(hit.position[0], wx, .0001);
    EXPECT_NEAR(hit.position[1], wy, .0001);
    EXPECT_NEAR(hit.position[2], p.z, .0001);
    EXPECT_NEAR(hit.uv[0], (wx - (wx < 0 ? -1.32 : 1.32) + 1.) / 2, .0005);
    EXPECT_NEAR(hit.uv[1], (.85 - wy) / 1.7, .0005);
    EXPECT_NEAR(hit.ior, 1.5, .001);
}

void check_panel_lighting(Renderer& view, scene::Camera const& camera, PanelProbes const& probes) {
    auto       frame = panel_frame();
    auto const revision = view.latest_completed_frame()->scene_revision;
    // Change one axis per step. Each path observation starts at sample zero.
    for (auto [software, path] : {std::pair{false, false}, {false, true}, {true, true}, {true, false}, {false, false}}) {
        auto const provider = software ? test::software_primary : test::visibility_buffer;
        provider.apply(frame);
        frame.path_transport = path;
        for (unsigned lobes : {1U, 2U, 3U, 0U}) {
            SCOPED_TRACE(std::format("{} paths={} lobes={}", provider.label, path, lobes));
            frame.direct_diffuse = lobes & 1;
            frame.direct_specular = lobes & 2;
            view.reset_surface_history();
            view.draw(camera, frame);
            auto const result = view.capture_linear();
            auto const completed = view.latest_completed_frame();
            ASSERT_TRUE(completed && completed->frame_id == view.last_recorded_frame_id());
            ASSERT_EQ(completed->scene_revision, revision);
            ASSERT_EQ(completed->render_width, 256U);
            ASSERT_EQ(completed->render_height, 128U);
            ASSERT_FALSE(completed->path_inspection);
            auto const& plan = completed->plan;
            ASSERT_EQ(plan.effective.path_wavefront, path);
            ASSERT_TRUE(plan.available() && provider.matches(plan));
            // Path Transport reports ownership of the disabled composable
            // methods. Neither camera substitution nor another constraint is allowed.
            EXPECT_EQ(plan.fallback_reasons(), path ? std::vector{FrameFallback::PathOwnsLighting} : std::vector<FrameFallback>{});
            ASSERT_EQ(plan.integrates_paths(), path);
            ASSERT_EQ(plan.path_uses_surface(), path && !software);
            auto const terms = transport_bit(TransportTerm::Unlit) | (lobes & 1 ? transport_bit(TransportTerm::DirectDiffuse) : 0U) |
                               (lobes & 2 ? transport_bit(TransportTerm::DirectSpecular) : 0U);
            EXPECT_EQ(plan.transport.surface, path ? 0U : terms);
            EXPECT_EQ(plan.transport.paths, path ? terms : 0U);
            EXPECT_EQ(plan.effective.technique, Technique::Off);
            EXPECT_EQ(plan.effective.direct_light_sampling, scene::DirectLightSampling::Exhaustive);
            EXPECT_FALSE(plan.executes(Stage::Denoise) || plan.executes(Stage::Reconstruction) || plan.executes(Stage::Upscaling));
            EXPECT_FALSE(plan.effective.frame_generation);
            ASSERT_TRUE(plan.executes(path ? Stage::Reference : Stage::Lighting));
            ASSERT_FALSE(completed->shader_variant().empty());
            ASSERT_EQ(completed->path_samples_generated, path ? 1U : 0U);
            if (path)
                ASSERT_EQ(completed->path_sample_begin, 0U);
            auto const hits = software ? std::vector<Renderer::SourceHit>{} : view.capture_source_hits();
            if (software && !path) {
                auto const ids = view.capture_surface_ids();
                for (auto const& p : probes)
                    EXPECT_EQ(ids.pixels.at(p.pixel()), p.id);
            }
            double worst = 0;
            for (auto const& p : probes) {
                SCOPED_TRACE(p.pixel());
                if (!software) {
                    auto const& hit = hits.at(p.pixel());
                    ASSERT_EQ(hit.entity, p.id);
                    if (p.id) {
                        EXPECT_EQ(hit.primitive, p.primitive);
                        EXPECT_TRUE(hit.front_face);
                        EXPECT_EQ(hit.triangle, 1U);
                    }
                }
                for (unsigned c = 0; c < 3; ++c) {
                    // V=L=N, E=pi. F0=.04, alpha=.25, G=1. Diffuse
                    // crosses the interface twice. D=16/pi for the highlight.
                    double const expected =
                        p.id ? (frame.direct_diffuse ? .96 * .96 * p.base[c] : 0.) + (frame.direct_specular ? .04 * 16 / 4 : 0.) : 0.;
                    double const actual = result.pixels.at(p.pixel() * 4 + c);
                    worst = std::max(worst, std::abs(actual - expected));
                    EXPECT_NEAR(actual, expected, expected == 0 ? 0 : .002 * expected + 1e-6);
                }
            }
            std::cout << std::format("Final {} paths={} lobes={} shader={} worst={} red={},{}\n", provider.label, path, lobes,
                                     completed->shader_variant(), worst, result.pixels.at(probes[0].pixel() * 4),
                                     result.pixels.at(probes[1].pixel() * 4));
            if (!path || lobes != 3)
                continue;
            for (bool wave : {true, false}) {
                SCOPED_TRACE(wave);
                auto control = frame;
                control.path_wavefront = wave;
                view.reset_surface_history();
                view.draw(camera, control);
                auto const ordinary = view.capture_linear();
                auto const baseline = view.latest_completed_frame();
                ASSERT_FALSE(baseline->path_inspection);
                ASSERT_EQ(baseline->plan.effective.path_wavefront, wave);
                ASSERT_TRUE(provider.matches(baseline->plan));
                ASSERT_EQ(baseline->path_sample_begin, 0U);
                ASSERT_EQ(baseline->path_samples_generated, 1U);
                std::cout << "TajsPT control " << provider.label << " " << baseline->shader_variant() << '\n';
                for (auto const& p : probes) {
                    SCOPED_TRACE(p.pixel());
                    PathSampleInspection hit;
                    ASSERT_NO_FATAL_FAILURE(inspect_path(view, camera, control, p, ordinary, hit));
                    for (unsigned c = 0; c < 3; ++c) {
                        auto const expected = p.id ? .9216 * p.base[c] + .16 : 0.;
                        EXPECT_NEAR(ordinary.pixels.at(4 * p.pixel() + c), expected, expected == 0 ? 0 : .002 * expected + 1e-6);
                        if (p.id) {
                            EXPECT_NEAR(hit.base_color[c], p.base[c], .001);
                            EXPECT_NEAR(hit.normal[c], c == 2 ? -1. : 0., .0001);
                        }
                    }
                    if (p.id) {
                        EXPECT_EQ(hit.roughness, .5F);
                        EXPECT_EQ(hit.metallic, 0.F);
                    }
                }
            }
        }
    }
}

void light_panel(scene::RenderWorldSnapshot& world) {
    auto& camera = world.camera;
    camera = {};
    camera.position = {0, 0, -6};
    camera.projection_kind = scene::CameraProjection::Orthographic;
    camera.orthographic_width_m = 256.F / 48;
    camera.orthographic_height_m = 128.F / 48;
    camera.near_distance_m = 1;
    camera.far_distance_m = 16;
    world.lights = test::world().lights;
    auto& light = world.lights.front().properties;
    light.direction = {0, 0, -1};
    light.intensity = std::numbers::pi_v<float>;
    light.color = {1, 1, 1};
    light.shadows = false;
    world.environment.strength = 0;
}

void accounting_panel(scene::RenderWorldSnapshot& world, PanelProbes& probes) {
    ASSERT_NO_FATAL_FAILURE(reopened_panel(Panel::Mask, world));
    light_panel(world);
    world.bounds.max.z = .25F;
    auto binding = world.sections.front().material.base_color_texture;
    auto mask = platform::decode_texture_image(binding.image->bytes());
    for (std::size_t i = 0; i < mask.pixels.size(); i += 4)
        mask.pixels[i] = mask.pixels[i + 1] = mask.pixels[i + 2] = 255;
    auto image = std::make_shared<assets::ImageAsset>();
    image->encoded = platform::encode_texture_png(mask);
    binding.image = image;
    world.sections.reserve(4);
    for (unsigned i = 0; i < 2; ++i) {
        auto&          row = world.sections[i];
        auto&          back = world.sections.emplace_back(row);
        bool const     left = row.transform._41 < 0;
        unsigned const x = left ? 24 : 152;
        back.id = left ? 12 : 13;
        back.primitive = 3;
        back.transform._43 = .25F;
        back.bounds = test::bounds(back);
        back.material = {};
        back.material.base_color = {.875F, .5F, .125F};
        back.material.double_sided = false;
        row.material = {};
        row.material.base_color = {.125F, .5F, .875F};
        row.material.double_sided = false;
        row.material.base_color_texture = binding;
        row.material.alpha_cutoff = .5F;
        probes[left ? 0 : 2] = {x, 89, row.id, row.primitive, i + 1, 0, {.125, .5, .875}};
        probes[left ? 1 : 3] = {x, 38, back.id, 3, i + 3, .25F, {.875, .5, .125}};
    }
    probes[4] = {128, 64, 0, 0, 0, 0, {}};
}

TEST(EditorImportedPanelGpu, RawContributionAccounting) {
    using enum TransportTerm;
    scene::RenderWorldSnapshot world;
    PanelProbes                probes{};
    ASSERT_NO_FATAL_FAILURE(accounting_panel(world, probes));
    world.environment.strength = 1;
    for (auto& row : world.sections) {
        row.material.unlit = row.transform._41 > 0;
        if (!row.material.unlit)
            row.material.emission = {.25F, .125F, .0625F};
    }
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(256, 128);
    view.set_world(world, true);
    for (auto primary : test::primary_cases) {
        SCOPED_TRACE(primary.label);
        auto frame = panel_frame();
        primary.apply(frame);
        frame.environment_lighting = true;
        auto draw = [&] {
            view.reset_surface_history();
            view.draw(world.camera, frame);
            EXPECT_TRUE(view.frame_plan().available() && primary.matches(view.frame_plan()));
            return view.capture_linear();
        };
        // At fixed visibility the only switch-independent radiance is
        // the right panel's unlit color. Never add that baseline twice.
        auto isolate = [&](bool emission, bool direct_d, bool direct_s, bool indirect_d, bool indirect_s, bool sky) {
            frame.surface_emission = emission;
            frame.direct_diffuse = direct_d;
            frame.direct_specular = direct_s;
            frame.diffuse_indirect = indirect_d ? scene::DiffuseIndirect::Environment : scene::DiffuseIndirect::Off;
            frame.specular_indirect = indirect_s ? scene::SpecularIndirect::Environment : scene::SpecularIndirect::Off;
            frame.visible_background = sky;
            return draw();
        };
        auto const base = isolate(false, false, false, false, false, false);
        auto const parts = std::array{isolate(true, false, false, false, false, false), isolate(false, true, false, false, false, false),
                                      isolate(false, false, true, false, false, false), isolate(false, false, false, true, false, false),
                                      isolate(false, false, false, false, true, false), isolate(false, false, false, false, false, true)};
        auto const hidden = isolate(true, true, true, true, true, false);
        auto const all = isolate(true, true, true, true, true, true);
        for (auto const& p : probes) {
            for (unsigned c = 0; c < 3; ++c) {
                unsigned const offset = p.pixel() * 4 + c;
                double const   baseline = base.pixels.at(offset);
                EXPECT_PRED2(test::matches_radiance, baseline, p.x == 152 ? p.base[c] : 0.);
                double total = baseline;
                for (auto const& part : parts)
                    total += part.pixels[offset] - baseline;
                double const expected = all.pixels[offset];
                EXPECT_PRED2(test::matches_radiance, total, expected);
                EXPECT_EQ(hidden.pixels[offset], p.id ? expected : 0.);
                if (p.x == 24) {
                    for (unsigned i = 0; i < 5; ++i)
                        EXPECT_GT(parts[i].pixels[offset], 0);
                    EXPECT_FALSE(test::matches_radiance(total + parts[3].pixels[offset], expected));
                    EXPECT_FALSE(test::matches_radiance(total - parts[1].pixels[offset], expected));
                } else if (!p.id)
                    EXPECT_GT(expected, 0);
            }
        }
        // With paths, removing a lobe can change the proposal. Inspect
        // the actual mixed response of one path instead of adding reruns.
        frame.path_transport = true;
        frame.reference_bounces = 2;
        for (bool wave : {true, false}) {
            frame.path_wavefront = wave;
            frame.path_pixel.reset();
            frame.visible_background = true;
            auto const ordinary = draw();
            bool       mixed = false;
            for (auto const& p : probes) {
                SCOPED_TRACE(std::format("wave={} pixel={},{}", wave, p.x, p.y));
                frame.path_pixel = std::array{p.x, p.y};
                for (bool sky : {true, false}) {
                    frame.visible_background = sky;
                    auto const image = draw();
                    auto const completed = view.latest_completed_frame();
                    ASSERT_EQ(completed->plan.effective.path_wavefront, wave);
                    ASSERT_NO_FATAL_FAILURE(test::check_path_sample(*completed, image, !p.id ? Background : p.x == 152 ? Unlit : Count));
                    auto const& sample = *completed->path_inspection;
                    for (unsigned c = 0; c < 3; ++c) {
                        double const expected = p.id || sky ? ordinary.pixels.at(4 * p.pixel() + c) : 0.;
                        EXPECT_PRED2(test::matches_radiance, sample.radiance[c], expected);
                        if (!p.id && sky)
                            EXPECT_GT(sample.term(Background)[c], 0);
                        if (p.x == 152)
                            EXPECT_PRED2(test::matches_radiance, sample.term(Unlit)[c], p.base[c]);
                        if (p.x != 24)
                            continue;
                        EXPECT_EQ(sample.term(Emission)[c], .25F / (1U << c));
                        // Same analytic normal-incidence control as M2.1.
                        EXPECT_PRED2(test::matches_radiance, sample.term(DirectDiffuse)[c], .9216 * p.base[c]);
                        EXPECT_PRED2(test::matches_radiance, sample.term(DirectSpecular)[c], .16);
                        mixed |= sample.term(IndirectDiffuse)[c] > 0 && sample.term(IndirectSpecular)[c] > 0;
                    }
                }
            }
            EXPECT_TRUE(mixed);
        }
    }
}

TEST(EditorImportedPanelGpu, MatchedPrimaryLighting) {
    scene::RenderWorldSnapshot world;
    PanelProbes                probes{};
    ASSERT_NO_FATAL_FAILURE(accounting_panel(world, probes));
    auto const&      camera = world.camera;
    graphics::Device device(test::validation());
    Renderer         view(device, test::shader_assets());
    view.resize(256, 128);
    view.set_world(world, true);
    ASSERT_NO_FATAL_FAILURE(check_panel_inputs(view, camera, probes));
    ASSERT_NO_FATAL_FAILURE(check_panel_lighting(view, camera, probes));

    // A cached result has no new camera ray. Do not retain a previous
    // pixel or accidentally report a later sample from the same batch.
    auto frame = panel_frame();
    frame.path_pixel = std::array{24U, 89U};
    EXPECT_THROW(view.draw(camera, frame), std::runtime_error);
    frame.path_transport = true;
    test::software_primary.apply(frame);
    frame.path_pixel = std::array{256U, 0U};
    EXPECT_THROW(view.draw(camera, frame), std::runtime_error);
    frame.reference_samples = 2;
    frame.reference_samples_per_frame = 2;
    view.reset_surface_history();
    frame.path_pixel = std::array{24U, 89U};
    view.draw(camera, frame);
    auto const first = view.latest_completed_frame();
    ASSERT_EQ(first->path_samples_generated, 2U);
    ASSERT_TRUE(first->path_inspection);
    EXPECT_EQ(first->path_inspection->sample, 0U);
    EXPECT_NEAR(first->path_inspection->position[0], (24 + .34772146 - 128) / 48, .0001);
    view.draw(camera, frame);
    auto const cached = view.latest_completed_frame();
    EXPECT_EQ(cached->path_samples_generated, 0U);
    EXPECT_FALSE(cached->path_inspection);
    EXPECT_TRUE(first->path_inspection);

    // Attaching the diagnostic to a live batch must neither restart the
    // mean nor accumulate entries from the second lane of the batch.
    frame.reference_samples = 4;
    view.draw(camera, frame);
    auto const later = view.latest_completed_frame();
    ASSERT_TRUE(later->path_inspection);
    EXPECT_EQ(later->path_inspection->sample, 2U);
    EXPECT_EQ(later->path_samples_total, 4U);
    EXPECT_EQ(later->path_inspection->radiance, first->path_inspection->radiance);
    EXPECT_EQ(later->path_inspection->contributions, first->path_inspection->contributions);

    // Check both general opaque kernels with a second bounce. This chart
    // has no mesh emitters. Only shader selection and the first hit are
    // under test here, not the estimator for a mesh light.
    for (auto traversal : {scene::RayTraversalMethod::Binary, scene::RayTraversalMethod::Compressed8}) {
        auto control = panel_frame();
        test::software_primary.apply(control);
        control.path_transport = true;
        control.path_wavefront = false;
        control.ray_build.traversal = traversal;
        control.reference_bounces = 2;
        control.diffuse_indirect = scene::DiffuseIndirect::Environment;
        control.mesh_light_sampling = true;
        Renderer other(device, test::shader_assets(), {}, RendererLifetime::WaitForIdle, control.ray_geometry_mode, control.ray_build);
        other.resize(256, 128);
        other.set_capture_world(world, std::span(&control, 1));
        other.draw(camera, control);
        auto const ordinary = other.capture_linear();
        bool const compressed = traversal == scene::RayTraversalMethod::Compressed8;
        ASSERT_EQ(other.latest_completed_frame()->shader_variant(),
                  compressed ? "TraceReferenceOpaque-compressed8.dxil" : "TraceReferenceOpaque.dxil");
        PathSampleInspection hit;
        ASSERT_NO_FATAL_FAILURE(inspect_path(other, camera, control, probes[1], ordinary, hit));
        EXPECT_EQ(other.latest_completed_frame()->shader_variant(),
                  compressed ? "TraceReferenceOpaque-compressed8-inspect.dxil" : "TraceReferenceOpaque-inspect.dxil");
    }
}

// Odd packs 216 in every fourth column, 24 elsewhere. The first
// reduction averages 129/64 source texels per output, rounded to UNORM8.
// x=17 and x=21 use M1.1's area-reduced trilinear expectations for
// lambda=log2(129/96). A traced sample uses bilinear level zero.
double panel_roughness(Panel variant, unsigned x, double dx, bool software) {
    if (variant == Panel::Original)
        return 52;
    if (!software)
        return x == 17 ? 99.5547 : 36.0889;
    double const texel = (x + dx - 16.64) * 129 / 96 - .5;
    auto const   left = static_cast<unsigned>(std::floor(texel));
    return std::lerp(left % 4 ? 24. : 216., (left + 1) % 4 ? 24. : 216., texel - left);
}

// The same stripe phase drives linear G/B and sRGB red. Only G is
// available in the raster guide. Predict both footprints independently.
TEST(EditorImportedPanelGpu, CorrelatedMaterialFootprints) {
    graphics::Device device(test::validation());
    for (bool opposed : {false, true}) {
        scene::RenderWorldSnapshot world;
        ASSERT_NO_FATAL_FAILURE(reopened_panel(Panel::Odd, world));
        light_panel(world);
        auto packed = panel_image(Panel::Odd, 1);
        auto color = packed;
        for (size_t i = 0; i < packed.pixels.size(); i += 4) {
            auto const g = packed.pixels[i + 1];
            packed.pixels[i + 2] = color.pixels[i] = opposed ? 240 - g : g;
            color.pixels[i + 1] = color.pixels[i + 2] = 128;
        }
        auto const encoded = [](core::RgbaImage const& image) {
            auto asset = std::make_shared<assets::ImageAsset>();
            asset->encoded = platform::encode_texture_png(image);
            return asset;
        };
        auto const base = encoded(color), mr = encoded(packed);
        for (auto& row : world.sections) {
            auto& m = row.material;
            m.normal_texture = m.emissive_texture = m.occlusion_texture = {};
            m.alpha_cutoff = 0;
            m.base_color = {1, 1, 1};
            m.metallic = m.roughness = 1;
            m.metallic_roughness_texture.image = mr;
            m.base_color_texture.image = base;
        }
        Renderer view(device, test::shader_assets());
        view.resize(256, 128);
        auto frame = panel_frame();
        test::visibility_buffer.apply(frame);
        frame.ray_build.asynchronous = false;
        frame.material_mip_upload_kib = 64;
        frame.capture_guides = true;
        view.set_interactive_world(world, frame);
        // A prepare advances one product. The minimum resident mip can
        // already be zero while the packed binding still sees mip one.
        for (unsigned promoted = 0; promoted <= 2; ++promoted) {
            view.draw(world.camera, frame);
            auto const textures = view.footprints().textures;
            ASSERT_EQ(view.material_mips().streamed, 2U);
            auto const packed_view =
                std::ranges::find_if(textures, [](auto const& t) { return t.stream && t.format == DXGI_FORMAT_R8G8B8A8_UNORM; });
            auto const color_view =
                std::ranges::find_if(textures, [](auto const& t) { return t.stream && t.format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB; });
            ASSERT_NE(packed_view, textures.end());
            ASSERT_NE(color_view, textures.end());
            auto const base_mip = packed_view->stream->resident;
            EXPECT_EQ(base_mip + color_view->stream->resident, 2 - promoted);
            auto const guide = view.capture_linear(Output::Normals);
            for (unsigned x : {17U, 21U}) {
                double const code = base_mip ? (x == 17 ? 112.2533 : 52.36) : panel_roughness(Panel::Odd, x, .5, false);
                double const actual = 255. * guide.pixels.at(4 * (256 * 38 + x) + 3);
                std::cout << std::format("x={} colorMip={} packedMip={} G={} expected={}\n", x, color_view->stream->resident, base_mip,
                                         actual, code);
                EXPECT_NEAR(actual, code, 2.);
            }
            device.wait_idle();
        }
        frame.path_transport = true;
        frame.capture_guides = false;
        ASSERT_EQ(frame_publication(frame, true, true).full_material_reader, Stage::Reference);
        view.set_interactive_world(world, frame);
        unsigned const left = world.sections.front().transform._41 < 0 ? 0U : 1U;
        auto const&    row = world.sections[left];
        for (bool magnified : {false, true}) {
            auto camera = world.camera;
            if (magnified) {
                // Keep the same two horizontal sample centers at twice the scale.
                camera.orthographic_width_m *= .5F;
                camera.orthographic_height_m *= .5F;
                camera.position.x = (17.5F - 128) / 96;
            }
            for (bool wave : {false, true}) {
                frame.path_wavefront = wave;
                view.reset_surface_history();
                view.draw(camera, frame);
                ASSERT_TRUE(test::visibility_buffer.matches(view.frame_plan()));
                EXPECT_EQ(view.material_mips().streamed, 0U);
                auto const ordinary = view.capture_linear();
                for (unsigned x : {17U, 21U}) {
                    PanelProbe const     p{magnified ? 17 + 2 * (x - 17) : x, 38, row.id, row.primitive, left + 1, 0, {}};
                    PathSampleInspection hit;
                    ASSERT_NO_FATAL_FAILURE(inspect_path(view, camera, frame, p, ordinary, hit));
                    double const filtered = panel_roughness(Panel::Odd, x, .5, magnified);
                    double const bilinear = panel_roughness(Panel::Odd, x, .5, true);
                    auto const   metal = [&](double g) { return (opposed ? 240 - g : g) / 255.; };
                    auto const   red = [&](double g) { return std::lerp(linear_code(24), linear_code(216), (255 * metal(g) - 24) / 192); };
                    // At normal incidence the two dielectric crossings each transmit 96%.
                    auto const response = [](double r, double m, double b) {
                        return .96 * .96 * b * (1 - m) + std::lerp(.04, b, m) / (4 * std::pow(r, 4));
                    };
                    double const actual = ordinary.pixels.at(4 * p.pixel());
                    double const replay = response(hit.roughness, hit.metallic, hit.base_color[0]);
                    std::cout << std::format(
                        "magnified={} opposed={} wave={} x={} G={} B={} red={} baseCode={} filteredCode={} radiance={} replay={} coherentFiltered={} coherentBase={}\n",
                        magnified, opposed, wave, x, 255 * hit.roughness, 255 * hit.metallic, hit.base_color[0], bilinear, filtered, actual,
                        replay, response(filtered / 255, metal(filtered), red(filtered)),
                        response(bilinear / 255, metal(bilinear), red(bilinear)));
                    if (!magnified)
                        EXPECT_GT(std::abs(filtered - bilinear), 4.);
                    EXPECT_NEAR(255. * hit.roughness, filtered, 2.);
                    EXPECT_NEAR(hit.metallic, metal(bilinear), 2. / 255);
                    EXPECT_NEAR(hit.base_color[0], red(bilinear), 2. / 255);
                    EXPECT_NEAR(actual, replay, .002 * replay + 1e-6);
                }
            }
        }
    }
}

TEST(EditorImportedPanelGpu, MatchedAuthoredFootprints) {
    graphics::Device device(test::validation());
    for (auto variant : {Panel::Original, Panel::Odd}) {
        scene::RenderWorldSnapshot world;
        ASSERT_NO_FATAL_FAILURE(reopened_panel(variant, world));
        light_panel(world);
        Renderer view(device, test::shader_assets());
        view.resize(256, 128);
        view.set_world(world, true);
        unsigned const left = world.sections.front().transform._41 < 0 ? 0U : 1U;
        auto const&    row = world.sections.at(left);
        auto const&    camera = world.camera;
        for (auto provider : test::primary_cases) {
            bool const software = provider.primary_visibility == scene::PrimaryVisibility::SoftwareRay;
            auto       guides = geometry_fixture_options(Output::Normals);
            provider.apply(guides);
            view.draw(camera, guides);
            ASSERT_TRUE(provider.matches(view.frame_plan()));
            auto const normal = view.capture_linear(Output::Normals);
            auto       frame = panel_frame();
            provider.apply(frame);
            for (auto [path, wave] : {std::pair{false, false}, {true, true}, {true, false}}) {
                frame.path_transport = path;
                frame.path_wavefront = wave;
                view.reset_surface_history();
                view.draw(camera, frame);
                auto const completed = view.latest_completed_frame();
                ASSERT_TRUE(provider.matches(completed->plan));
                ASSERT_EQ(completed->plan.integrates_paths(), path);
                ASSERT_EQ(completed->plan.effective.path_wavefront, wave);
                ASSERT_FALSE(completed->path_inspection);
                auto const ordinary = view.capture_linear();
                for (unsigned x : {17U, 21U}) {
                    PanelProbe const p{x, 38, row.id, row.primitive, left + 1, 0, {linear_code(224), linear_code(42), linear_code(33)}};
                    SCOPED_TRACE(std::format("odd={} {} x={} {}", variant == Panel::Odd, provider.label, x, completed->shader_variant()));
                    double const center = panel_roughness(variant, x, .5, software);
                    double const guide = 255. * normal.pixels.at(4 * p.pixel() + 3);
                    EXPECT_NEAR(guide, center, 2.);
                    double rough = guide;
                    if (path) {
                        PathSampleInspection hit;
                        ASSERT_NO_FATAL_FAILURE(inspect_path(view, camera, frame, p, ordinary, hit));
                        auto const [dx, dy] = camera_offset(x, p.y, software);
                        rough = 255. * hit.roughness;
                        EXPECT_NEAR(rough, panel_roughness(variant, x, dx, software), 2.);
                        double const v = (p.y + dy - 23.2) / 81.6;
                        EXPECT_NEAR(255. * hit.metallic, variant == Panel::Odd ? 32 + 5 * (32 * v - .5) : 183., 2.);
                        // Replay the measured inputs in the independent GGX reference.
                        // Both interface crossings see the same cosine at V=L=-Z.
                        auto const       mapped = test::tm1::unit({hit.normal[0], hit.normal[1], hit.normal[2]});
                        double const     transmission = .96 * (1 - std::pow(1 + mapped[2], 5));
                        std::array const n{61., -1., -247.};
                        for (unsigned c = 0; c < 3; ++c) {
                            EXPECT_NEAR(hit.base_color[c], p.base[c], 2. / 255);
                            EXPECT_NEAR(hit.normal[c], n[c] / std::hypot(61., 1., 247.), .004);
                            double const diffuse = hit.base_color[c] * (1. - hit.metallic) * transmission * transmission * (-mapped[2]);
                            double const f0 = std::lerp(.04, double(hit.base_color[c]), double(hit.metallic));
                            double const expected =
                                diffuse + std::numbers::pi * test::tm1::specular(mapped, {0, 0, -1}, {0, 0, -1}, hit.roughness, f0);
                            EXPECT_NEAR(ordinary.pixels.at(4 * p.pixel() + c), expected, .002 * expected + 1e-6);
                        }
                    }
                    double const red = ordinary.pixels.at(4 * p.pixel());
                    EXPECT_GT(red, 0.);
                    std::cout << std::format("odd={} {} x={} {} guide={} roughness={} red={}\n", variant == Panel::Odd, provider.label, x,
                                             completed->shader_variant(), guide, rough, red);
                }
            }
        }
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
