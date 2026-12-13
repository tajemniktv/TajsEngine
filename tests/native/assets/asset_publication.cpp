#include "editor/asset_preview_source.h"
#include "engine/assets/native_import.h"
#include "engine/assets/texture_product.h"
#include "engine/platform/png.h"
#include "engine/project/project_authoring_session.h"
#include "engine/runtime/play_session.h"
#include "engine/renderer/frame/renderer.h"
#include "tests/support/graphics.h"
#include "engine/scene/authoring.h"
#include "tests/support/environment.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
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

template <class Observe> void exercise_publication(Observe observe) {
    test::TestDirectory temp;
    auto const          source = temp.path() / L"Paint.png";
    auto const          project = temp.path() / L"Project" / L"Paint.tproject";
    fs::create_directory(project.parent_path());
    assets::DerivedDataOptions const cache{.directory = temp.path() / L"Cache"};
    auto const                       import_image = [&](assets::AssetDatabase& database, assets::AssetId existing = {}) {
        return assets::apply_native_import(database, assets::read_native_import(source, assets::AssetKind::Texture2D),
                                           {.project_root = project.parent_path(), .existing = existing})
            .asset;
    };

    scene::ProjectAuthoringSession session;
    assets::AssetId                texture, material, root;
    {
        assets::AssetDatabase catalog;
        write_pattern(source, 64);
        texture = import_image(catalog);
        material = catalog.create("Shared paint", assets::MaterialAsset{});
        catalog.set_material_texture(material, "base_color_texture", assets::AssetTextureBinding{texture});
        auto level = scene::create_default_scene();
        for (auto x : {-1.F, 1.F}) {
            auto const box = scene::create_entity(level, catalog, scene::EntityTemplate::Box, {x, 0, 3});
            scene::apply_asset_edit(
                level, catalog,
                {.operation = scene::AssetOperation::AssignMaterial, .asset = material, .property = "surface", .entity = box});
        }
        root = catalog.create("Main", assets::SceneAsset{std::move(level)});
        session.reset(scene::NativeProject::create(project, "Paint", catalog, root));
    }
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
        ASSERT_EQ(import_image(*next, texture), texture);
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
        EXPECT_THROW(static_cast<void>(import_image(broken, texture)), std::exception);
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
    play->set_light_intensity(play->level().active_sun, 3.F);
    play->advance(std::chrono::milliseconds{20});
    ASSERT_FALSE(original.expired());
    expect_shared(play->world(), original.lock());
    play.reset();
    EXPECT_TRUE(original.expired());

    ASSERT_TRUE(fs::remove(source));
    assets::DerivedDataOptions const bulk{.directory = project.parent_path() / L"Bulk"};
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
TEST(AssetsPublication, ReimportKeepsPlayAndDelayedPreviewOnTheirOwnRevision) {
    exercise_publication([](auto const&, auto const&, auto const&) {});
}

TEST(AssetsPublicationGpu, ReimportChangesBothSurfacesAndPreservesPlayPixels) {
    exercise_publication(
        [](scene::RenderWorldSnapshot const& previous, scene::RenderWorldSnapshot const& edited, scene::RenderWorldSnapshot const& play) {
            graphics::Device   device(test::validation());
            renderer::Renderer viewer(device, test::shader_assets());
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
            viewer.draw(camera, frame, renderer::FrameExecution::Queued);
            auto const after = capture(edited);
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
} // namespace
