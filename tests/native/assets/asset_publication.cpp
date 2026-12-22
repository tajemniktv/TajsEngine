#include "editor/asset_preview_source.h"
#include "editor/navigation_job.h"
#include "engine/assets/engine_content.h"
#include "engine/assets/native_import.h"
#include "engine/assets/texture_product.h"
#include "engine/platform/png.h"
#include "engine/project/project_authoring_session.h"
#include "engine/runtime/play_session.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/renderer/geometry/render_resources.h"
#include "tests/support/graphics.h"
#include "tests/support/gpu_gate.h"
#include "engine/scene/authoring.h"
#include "engine/scene/world_cells.h"
#include "tests/support/environment.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {
using namespace tajs;
namespace fs = std::filesystem;

void write_pattern(fs::path const& source, std::uint8_t red) {
    std::vector<std::uint8_t> pixels;
    for (unsigned i = 0; i < 16; ++i) {
        pixels.insert(pixels.end(), {i % 2 == 0 ? red : std::uint8_t{0}, 0, 0, 255});
    }
    platform::write_png(source, 4, 4, std::move(pixels));
}

assets::TextureProduct prepare(assets::ImageAsset const& image, assets::DerivedDataOptions const& cache,
                               assets::TextureColorSpace space = assets::TextureColorSpace::SRgb) {
    auto const decoded = assets::decoded_texture(image.encoded, 0, cache);
    return assets::build_texture_product(decoded, {.color_space = space}, cache);
}

void expect_shared(scene::RenderWorldSnapshot const& snapshot, std::shared_ptr<assets::ImageAsset const> const& image) {
    ASSERT_EQ(snapshot.sections.size(), 2U);
    for (auto const& section : snapshot.sections) {
        EXPECT_EQ(section.material.base_color_texture.image, image);
    }
}

struct PaintProject {
    test::TestDirectory temp;
    fs::path const      source = temp.path() / L"Paint.png";
    fs::path const      project = temp.path() / L"Project" / L"Paint.tproject";
    assets::AssetId     texture, material;

    assets::AssetId import_image(assets::AssetDatabase& database, assets::AssetId existing = {}) const {
        return assets::apply_native_import(database, assets::read_native_import(source, assets::AssetKind::Texture2D),
                                           {.project_root = project.parent_path(), .existing = existing})
            .asset;
    }

    void create_material(assets::AssetDatabase& catalog) {
        fs::create_directory(project.parent_path());
        write_pattern(source, 64);
        texture = import_image(catalog);
        material = catalog.create("Shared paint", assets::MaterialAsset{});
        catalog.set_material_texture(material, "base_color_texture", assets::AssetTextureBinding{texture});
    }

    scene::EntityId box(scene::SceneDocument& level, assets::AssetDatabase& catalog, DirectX::XMFLOAT3 position) const {
        auto const entity = scene::create_entity(level, catalog, scene::EntityTemplate::Box, position);
        scene::apply_asset_edit(
            level, catalog,
            {.operation = scene::AssetOperation::AssignMaterial, .asset = material, .property = "surface", .entity = entity});
        return entity;
    }
};

template <class Observe> void exercise_publication(Observe observe) {
    PaintProject                     paint;
    auto const&                      source = paint.source;
    auto const&                      project = paint.project;
    assets::DerivedDataOptions const cache{.directory = paint.temp.path() / L"Cache"};

    scene::ProjectAuthoringSession session;
    assets::AssetId                root;
    {
        assets::AssetDatabase catalog;
        paint.create_material(catalog);
        auto level = scene::create_default_scene();
        for (auto x : {-1.F, 1.F}) {
            paint.box(level, catalog, {x, 0, 3});
        }
        root = catalog.create("Main", assets::SceneAsset{std::move(level)});
        session.reset(scene::NativeProject::create(project, "Paint", catalog, root));
    }
    auto const texture = paint.texture;
    auto const material = paint.material;
    ASSERT_EQ(session.open_scene(session.project()->startup_scene()), root);
    auto       play = std::make_unique<runtime::PlaySession>(*session.find_scene(root)->document, *session.database());
    auto const published = [&] { return scene::extract_render_world(*session.find_scene(root)->document, *session.database()); };
    auto const bound = [&] { return session.database()->resolve_material(material).base_color_texture.image; };
    std::weak_ptr<assets::ImageAsset const> const original = bound();
    ASSERT_FALSE(original.expired());
    expect_shared(play->world(), original.lock());
    ASSERT_TRUE(std::ranges::contains(editor::asset_preview_dependencies(*session.database(), material), texture));

    std::vector<std::uint8_t> refreshed;
    {
        auto const old_catalog = session.database();
        auto const old_world = published();
        // Hold the original preview at the boundary between resolving immutable
        // material dependencies and preparing the sampled texture. On early exit
        // the promise breaks before the future joins, so failures cannot hang.
        std::future<assets::TextureProduct> delayed;
        std::promise<void>                  resume;
        std::promise<void>                  resolved;
        auto                                ready = resolved.get_future();
        delayed = std::async(
            std::launch::async, [old_catalog, material, cache, gate = resume.get_future(), signal = std::move(resolved)]() mutable {
                auto        preview = std::get<scene::RenderWorldSnapshot>(editor::build_asset_preview(*old_catalog, material, 64, false));
                auto const& image = preview.sections.at(0).material.base_color_texture.image;
                if (!image) {
                    throw std::runtime_error("Old material preview lost its image.");
                }
                signal.set_value();
                gate.get();
                return prepare(*image, cache);
            });
        ASSERT_EQ(ready.wait_for(std::chrono::seconds{10}), std::future_status::ready);
        ready.get();

        write_pattern(source, 255);
        auto next = std::make_shared<assets::AssetDatabase>(*session.database());
        ASSERT_EQ(paint.import_image(*next, texture), texture);
        auto const change = session.commit({.database = std::move(next)});
        ASSERT_EQ(change.render_inputs.size(), 1U);
        EXPECT_EQ(change.render_inputs.front(), (scene::DocumentKey{scene::DocumentKind::Asset, texture}));
        ASSERT_TRUE(old_catalog->find(material)->shares_payload(*session.database()->find(material)));
        ASSERT_TRUE(old_catalog->find(root)->shares_payload(*session.database()->find(root)));
        auto const current = bound();
        ASSERT_NE(current, nullptr);
        ASSERT_NE(current, original.lock());
        expect_shared(published(), current);
        expect_shared(old_world, original.lock());

        auto const preview = std::get<scene::RenderWorldSnapshot>(editor::build_asset_preview(*session.database(), material, 64, false));
        ASSERT_EQ(preview.sections.at(0).material.base_color_texture.image, current);
        refreshed = prepare(*current, cache).bytes;
        ASSERT_EQ(refreshed.at(0), 255);
        auto const warm = assets::derived_data_usage(cache);
        ASSERT_GT(warm, 0U);
        auto const linear = prepare(*current, cache, assets::TextureColorSpace::Linear);
        EXPECT_NE(linear.bytes, refreshed);
        EXPECT_GT(assets::derived_data_usage(cache), warm);

        session.restore(scene::HistoryDirection::Undo);
        expect_shared(published(), original.lock());
        session.restore(scene::HistoryDirection::Redo);
        expect_shared(published(), current);
        std::ofstream(source, std::ios::binary | std::ios::trunc) << "damaged PNG";
        auto const generation = session.database();
        auto       broken = *generation;
        EXPECT_THROW(static_cast<void>(paint.import_image(broken, texture)), std::exception);
        EXPECT_TRUE(broken.find(texture)->shares_payload(*generation->find(texture)));
        ASSERT_EQ(session.database(), generation);
        session.save_all();

        observe(old_world, published(), play->world());
        resume.set_value();
        auto const old = delayed.get();
        EXPECT_EQ(old.bytes.at(0), 64);
        EXPECT_EQ(prepare(*bound(), cache).bytes, refreshed);
        expect_shared(published(), current);
    }

    session.reset();
    // Force the old Play copy to re-extract from its own catalog after the
    // editor and its undo history have both released their references.
    play->set_light_intensity(play->level().entities()[1], 3.F);
    play->advance(std::chrono::milliseconds{20});
    ASSERT_FALSE(original.expired());
    expect_shared(play->world(), original.lock());
    play.reset();
    EXPECT_TRUE(original.expired());

    ASSERT_TRUE(fs::remove(source));
    assets::DerivedDataOptions const bulk{.directory = project.parent_path() / L"Packs"};
    ASSERT_TRUE(fs::is_directory(bulk.directory));
    EXPECT_FALSE(assets::derived_data_directory_usable(bulk));
    EXPECT_EQ(assets::clear_derived_data(bulk), 0U);
    ASSERT_GT(assets::clear_derived_data(cache), 0U);
    EXPECT_EQ(assets::derived_data_usage(cache), 0U);
    session.reset(std::make_unique<scene::NativeProject>(project));
    ASSERT_EQ(session.open_scene(session.project()->startup_scene()), root);
    auto const reopened = bound();
    ASSERT_NE(reopened, nullptr);
    EXPECT_EQ(session.database()->find(texture)->get<assets::Texture2DAsset>()->image, reopened);
    expect_shared(published(), reopened);
    EXPECT_EQ(prepare(*reopened, cache).bytes, refreshed);

    // Only the just-regenerated image and mip products are in this isolated cache.
    unsigned damaged = 0;
    for (auto const& entry : fs::directory_iterator(cache.directory)) {
        if (entry.path().extension() == L".product") {
            std::ofstream(entry.path(), std::ios::binary | std::ios::trunc) << "damaged cache";
            ++damaged;
        }
    }
    ASSERT_GT(damaged, 0U);
    EXPECT_EQ(prepare(*reopened, cache).bytes, refreshed);
}
TEST(AssetsPublication, MaterialPreviewUsesSelectedGeometryWithoutChangingSlots) {
    PaintProject          paint;
    assets::AssetDatabase catalog;
    paint.create_material(catalog);
    auto const  plane = assets::engine_primitive_id(assets::PrimitiveKind::Plane);
    auto const* source = catalog.find(plane)->get<assets::StaticMeshAsset>();
    auto const  preview = [&](editor::MaterialPreview settings) {
        return std::get<scene::RenderWorldSnapshot>(editor::build_asset_preview(catalog, paint.material, 64, false, settings));
    };
    auto const lit = preview({.mesh = plane, .backlight = true});
    ASSERT_EQ(lit.sections.size(), 1U);
    EXPECT_EQ(lit.sections.front().mesh, source->primitives.front().mesh);
    EXPECT_TRUE(lit.sections.front().material.base_color_texture.image);
    EXPECT_EQ(source->slots.front().material, assets::engine_material_id);
    EXPECT_LT(lit.lights.at(0).properties.direction.y, 0.F);
    EXPECT_GT(preview({}).lights.at(0).properties.direction.y, 0.F);
    catalog.set_material_texture(paint.material, "base_color_texture", assets::AssetTextureBinding{paint.texture, 1U});
    EXPECT_THROW(preview({.mesh = plane}), std::runtime_error);
    EXPECT_EQ(preview({}).sections.at(0).material.base_color_texture.texcoord, 1U);
}

TEST(AssetsPublication, ReimportKeepsPlayAndDelayedPreviewOnTheirOwnRevision) {
    exercise_publication([](auto const&, auto const&, auto const&) {});
}

TEST(AssetsPublicationGpu, ReimportChangesBothSurfacesAndPreservesPlayPixels) {
    exercise_publication(
        [](scene::RenderWorldSnapshot const& previous, scene::RenderWorldSnapshot const& edited, scene::RenderWorldSnapshot const& play) {
            graphics::Device   device(test::validation());
            auto               resources = std::make_shared<renderer::RenderResources>(device);
            renderer::Renderer viewer(device, test::shader_assets(), resources);
            renderer::Renderer producer(device, test::shader_assets(), resources);
            constexpr unsigned width = 128, height = 80;
            viewer.resize(width, height);
            scene::Camera          camera{.position = {0, 0, -2}};
            renderer::FrameOptions frame;
            frame.output = renderer::Output::BaseColor;
            frame.ambient_occlusion = false;
            auto const capture = [&](scene::RenderWorldSnapshot const& snapshot) {
                viewer.set_world(snapshot, false);
                viewer.draw(camera, frame);
                return viewer.capture();
            };
            auto const before = capture(previous);
            auto const original_revision = viewer.world_revision();
            EXPECT_EQ(producer.set_world(edited, false).texture_uploads, 1U);
            viewer.draw(camera, frame, renderer::FrameExecution::Queued);
            EXPECT_EQ(viewer.set_world(edited, false).texture_uploads, 0U);
            auto const replacement = viewer.world_revision();
            EXPECT_GT(replacement.revision, original_revision.revision);
            auto const entry = viewer.world_changes().lookup(replacement);
            ASSERT_TRUE(entry);
            EXPECT_TRUE(entry->materials);
            EXPECT_FALSE(entry->geometry);
            EXPECT_TRUE(viewer.world_changes().since(original_revision, scene::ChangeConsumer::Probes).full);
            viewer.draw(camera, frame);
            auto const after = viewer.capture();
            ASSERT_EQ(before.size(), 4U * width * height);
            ASSERT_EQ(after.size(), before.size());
            for (auto start : {0U, width / 2}) {
                unsigned brighter = 0;
                for (auto y = 0U; y < height; ++y) {
                    for (auto x = start; x < start + width / 2; ++x) {
                        auto const index = 4U * (y * width + x);
                        if (after[index] > before[index] + 16) {
                            ++brighter;
                        }
                    }
                }
                EXPECT_GT(brighter, 16U);
            }
            EXPECT_TRUE(capture(play) == before);
        });
}

TEST(AssetsPublicationGpu, TwoViewsRecoverAcrossCellUnloadAndReimport) {
    PaintProject                   paint;
    scene::ProjectAuthoringSession session;
    assets::AssetId                root;
    scene::EntityId                west, east, caster, prop;
    float                          seam;
    {
        assets::AssetDatabase catalog;
        paint.create_material(catalog);
        auto level = scene::create_default_scene();
        west = scene::create_entity(level, catalog, scene::EntityTemplate::Terrain, {});
        east = scene::add_terrain_region(level, catalog, west, 1, 0);
        seam = scene::terrain_data(level, catalog, west)->terrain->width_m / 2;
        caster = paint.box(level, catalog, {seam - 1, 1, 3});
        prop = paint.box(level, catalog, {seam + 1, 1, 3});
        scene::reparent(level, caster, west);
        scene::reparent(level, prop, east);
        level.navigation = scene::NavigationSettings{.bounds = {{seam - 4, -1, -4}, {seam + 4, 3, 5}}};
        root = catalog.create("Main", assets::SceneAsset{std::move(level)});
        session.reset(scene::NativeProject::create(paint.project, "Terrain", catalog, root));
    }
    ASSERT_EQ(session.open_scene(session.project()->startup_scene()), root);
    auto const         document = [&] { return session.find_scene(root)->document; };
    auto const         extract = [&] { return scene::extract_render_world(*document(), *session.database()); };
    graphics::Device   device(test::validation());
    auto const         resources = std::make_shared<renderer::RenderResources>(device);
    renderer::Renderer detail(device, test::shader_assets(), resources), overview(device, test::shader_assets(), resources);
    detail.resize(128, 80);
    overview.resize(160, 96);
    scene::Camera const    near_view{.position = {seam - .25F, 1, -2}}, far_view{.position = {seam, 1, -4}};
    renderer::FrameOptions frame{.technique = renderer::Technique::Filtered, .ambient_occlusion = false};
    frame.gpu_occlusion_culling = true;
    frame.capture_occlusion_counts = true;
    frame.gpu_frustum_culling = false;
    device.set_optional_resources_enabled(false);
    auto const before = device.gpu_memory_snapshot();
    {
        auto const world = extract();
        ASSERT_EQ(world.resident_cell_count, 2U);
        detail.set_world(world, false);
        EXPECT_EQ(overview.set_world(world, false).texture_uploads, 0U);
    }
    detail.draw(near_view, frame);
    overview.draw(far_view, frame);
    EXPECT_FALSE(detail.frame_plan().executes(renderer::Stage::OcclusionCulling));
    EXPECT_FALSE(overview.frame_plan().executes(renderer::Stage::ShadowCulling));
    auto const original = overview.capture_surface_ids().pixels;
    ASSERT_TRUE(std::ranges::contains(original, caster));
    ASSERT_TRUE(std::ranges::contains(original, prop));
    auto const paint_pixels = [&](renderer::Renderer& view) {
        auto color = frame;
        color.output = renderer::Output::BaseColor;
        view.draw(far_view, color);
        return view.capture();
    };
    auto const original_paint = paint_pixels(overview);
    // Base Color omits shadow casters. Restore Lighting before comparing publications across the edit.
    overview.draw(far_view, frame);
    auto       play = std::make_unique<runtime::PlaySession>(*document(), *session.database());
    auto const first_detail = detail.world_revision();
    auto const first_overview = overview.world_revision();
    EXPECT_NE(first_detail.generation, first_overview.generation);
    auto const inputs = [&] {
        auto const publication = detail.world_revision();
        return editor::NavigationInputs{detail.diagnostics_id(), publication.revision, document(), session.database()};
    };
    std::unique_ptr<editor::NavigationJob> slot;
    editor::NavigationJob::submit(slot, inputs(), true);

    auto level = *document();
    level.patch<scene::TransformComponent>(caster, [](auto& pose) { pose.position.y += .75F; });
    write_pattern(paint.source, 255);
    auto next = std::make_shared<assets::AssetDatabase>(*session.database());
    ASSERT_EQ(paint.import_image(*next, paint.texture), paint.texture);
    auto const change = session.commit({.scene = root, .document = std::move(level), .database = std::move(next)});
    EXPECT_TRUE(std::ranges::contains(change.render_inputs, scene::DocumentKey{scene::DocumentKind::Asset, paint.texture}));
    EXPECT_TRUE(std::ranges::contains(change.render_inputs, scene::DocumentKey{scene::DocumentKind::Scene, root}));
    EXPECT_THROW(editor::NavigationJob::submit(slot, inputs(), false), std::invalid_argument);

    // Both views have the same committed inputs. Only the near view loses
    // the eastern region and retires its previous targets behind a fence.
    auto edited = extract();
    auto local = edited;
    local.camera = near_view;
    edited.camera = far_view;
    auto const cells = scene::index_world_cells(*document(), *session.database());
    auto const resident = std::ranges::find(cells.cells, west, &scene::WorldCell::id);
    ASSERT_NE(resident, cells.cells.end());
    device.wait_idle();
    auto const idle = device.gpu_memory_snapshot();
    ASSERT_GT(idle.admission.denials, before.admission.denials);
    test::run_with_gpu_held(device, [&] {
        detail.draw(near_view, frame, renderer::FrameExecution::Queued);
        EXPECT_FALSE(device.submission_complete(device.last_submission()));
        EXPECT_TRUE(scene::stream_render_cells(local, near_view.position, resident->bytes));
        EXPECT_EQ(local.resident_cell_count, 1U);
        EXPECT_LE(local.resident_cell_bytes, resident->bytes);
        EXPECT_TRUE(std::ranges::contains(local.excluded_cells, east));
        EXPECT_EQ(detail.set_world(std::move(local), false).texture_uploads, 1U);
        detail.resize(160, 96);
        auto const held = device.gpu_memory_snapshot();
        EXPECT_GT(held.total.pending_retirement_bytes, idle.total.pending_retirement_bytes);
        EXPECT_LE(held.total.pending_retirement_bytes, held.total.allocated_bytes);
        std::cout << "In-flight/allocated GPU bytes " << held.total.pending_retirement_bytes << "/" << held.total.allocated_bytes
                  << ", denied optional allocations " << held.admission.denials - before.admission.denials << '\n';
    });
    EXPECT_EQ(overview.world_revision(), first_overview);
    EXPECT_EQ(overview.set_world(std::move(edited), false).texture_uploads, 0U);
    auto const newer_detail = detail.world_revision();
    auto const newer_overview = overview.world_revision();
    EXPECT_GT(newer_detail.revision, first_detail.revision);
    EXPECT_GT(newer_overview.revision, first_overview.revision);
    EXPECT_EQ(newer_detail.generation, first_detail.generation);
    EXPECT_EQ(newer_overview.generation, first_overview.generation);
    auto const detail_entry = detail.world_changes().lookup(newer_detail);
    auto const overview_entry = overview.world_changes().lookup(newer_overview);
    ASSERT_TRUE(detail_entry && overview_entry);
    EXPECT_TRUE(detail_entry->membership && detail_entry->casters);
    EXPECT_TRUE(overview_entry->geometry && overview_entry->casters && overview_entry->materials);
    EXPECT_FALSE(overview_entry->membership);
    EXPECT_FALSE(detail.world_changes().lookup(newer_overview));
    detail.draw(near_view, frame);
    overview.draw(far_view, frame);
    auto const limited = detail.capture_surface_ids().pixels;
    auto const complete = overview.capture_surface_ids().pixels;
    EXPECT_TRUE(std::ranges::contains(limited, caster));
    EXPECT_FALSE(std::ranges::contains(limited, prop));
    EXPECT_TRUE(std::ranges::contains(complete, caster));
    EXPECT_TRUE(std::ranges::contains(complete, prop));
    ASSERT_EQ(original.size(), complete.size());
    EXPECT_NE(original, complete);

    // The superseded bake cannot overwrite the newer Scene, even if it
    // finished before the owner noticed the edit. The same slot recovers.
    EXPECT_FALSE(slot->take(inputs()));
    EXPECT_EQ(slot->timing().outcome, core::BackgroundOutcome::Canceled);
    std::cout << "Superseded navigation input bytes " << slot->timing().input_bytes << ", completion age ns "
              << slot->timing().completion_age.count() << ", near/full cell bytes " << resident->bytes << "/"
              << play->world().resident_cell_bytes << '\n';
    slot.reset();
    editor::NavigationJob::submit(slot, inputs(), false);
    auto const preview = slot->take(inputs());
    ASSERT_TRUE(preview);
    EXPECT_GT(preview->sample_count, 0U);
    slot.reset();
    device.set_optional_resources_enabled(true);
    device.set_optional_growth_limit(8U * 1024U * 1024U);
    detail.draw(near_view, frame);
    overview.draw(far_view, frame);
    EXPECT_TRUE(detail.frame_plan().executes(renderer::Stage::OcclusionCulling));
    EXPECT_TRUE(overview.frame_plan().executes(renderer::Stage::OcclusionCulling));
    EXPECT_EQ(detail.world_revision(), newer_detail);
    EXPECT_EQ(overview.world_revision(), newer_overview);
    EXPECT_EQ(detail.capture_surface_ids().pixels, limited);
    EXPECT_EQ(overview.capture_surface_ids().pixels, complete);

    // Capture Base Color only after checking that resource recovery kept the Lighting publication stable.
    auto const current_paint = paint_pixels(overview);
    ASSERT_EQ(current_paint.size(), original_paint.size());
    ASSERT_EQ(current_paint.size(), complete.size() * 4U);
    // The eastern prop did not move. Its pixels can only change because
    // the shared paint was replaced.
    unsigned brighter = 0;
    for (std::size_t pixel = 0; pixel < complete.size(); ++pixel) {
        if (complete[pixel] == prop && original[pixel] == prop && current_paint[4 * pixel] > original_paint[4 * pixel] + 16) {
            ++brighter;
        }
    }
    EXPECT_GT(brighter, 16U);

    session.save_all();
    session.reset();
    play->set_light_intensity(play->level().entities()[1], 3.F);
    play->advance(std::chrono::milliseconds{20});
    EXPECT_EQ(play->world().resident_cell_count, 2U);
    detail.set_world(play->world(), false);
    detail.draw(far_view, frame);
    EXPECT_EQ(detail.capture_surface_ids().pixels, original);
    EXPECT_EQ(paint_pixels(detail), original_paint);
    play.reset();
    detail.set_world({}, false);
    overview.set_world({}, false);
    session.reset(std::make_unique<scene::NativeProject>(paint.project));
    ASSERT_EQ(session.open_scene(session.project()->startup_scene()), root);
    EXPECT_FLOAT_EQ(document()->get<scene::TransformComponent>(caster).position.y, 1.75F);
    auto const reopened = extract();
    ASSERT_EQ(reopened.resident_cell_count, 2U);
    detail.set_world(reopened, false);
    detail.draw(far_view, frame);
    EXPECT_EQ(detail.capture_surface_ids().pixels, complete);
    EXPECT_EQ(paint_pixels(detail), current_paint);
    device.wait_idle();
    EXPECT_EQ(device.gpu_memory_snapshot().total.pending_retirement_bytes, idle.total.pending_retirement_bytes);
}
} // namespace
