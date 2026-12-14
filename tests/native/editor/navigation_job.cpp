#include "tests/support/environment.h"
#include "editor/navigation_job.h"
#include "engine/scene/authoring.h"
#include "engine/scene/navigation.h"
#include "engine/scene/navigation_mesh.h"
#include "engine/scene/scene_instances.h"

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using namespace tajs;
using namespace tajs::editor;

NavigationInputs navigation_inputs() {
    auto document = std::make_shared<scene::SceneDocument>();
    auto catalog = std::make_shared<assets::AssetDatabase>();
    scene::create_entity(*document, *catalog, scene::EntityTemplate::Terrain, {});
    document->navigation = scene::NavigationSettings{.bounds = {{-4, -1, -4}, {4, 3, 4}}};
    return {3, 7, document, catalog};
}

TEST(EditorNavigationJob, PublishesOneDetachedResultOrReportsFailure) {
    auto          inputs = navigation_inputs();
    auto const    submitted = std::chrono::steady_clock::now();
    NavigationJob preview(inputs, false);
    auto const    samples = preview.take(inputs);
    auto const    elapsed = std::chrono::steady_clock::now() - submitted;
    ASSERT_TRUE(samples);
    EXPECT_FALSE(samples->document);
    EXPECT_GT(samples->sample_count, 0U);
    EXPECT_FALSE(samples->tile_failed);
    EXPECT_FALSE(samples->edges.empty());
    ASSERT_TRUE(samples->preview_mesh);
    EXPECT_GT(samples->preview_mesh->tile_stats().rebuilt, 0U);
    NavigationJob repeat(inputs, false, samples->preview_mesh);
    auto const    cached = repeat.take(inputs);
    ASSERT_TRUE(cached && cached->preview_mesh);
    EXPECT_EQ(cached->preview_mesh->tile_stats().rebuilt, 0U);
    EXPECT_EQ(cached->preview_mesh->tile_stats().reused, samples->preview_mesh->tile_stats().resident);
    EXPECT_EQ(cached->edges.size(), samples->edges.size());
    EXPECT_EQ(samples->sample_count, samples->samples.size());
    auto const serial_start = std::chrono::steady_clock::now();
    auto const serial = scene::bake_navigation(*inputs.document, *inputs.catalog, *inputs.document->navigation).sample_positions(4800U);
    auto const serial_elapsed = std::chrono::steady_clock::now() - serial_start;
    ASSERT_EQ(serial.size(), samples->samples.size());
    for (std::size_t i = 0; i < serial.size(); ++i) {
        EXPECT_EQ(serial[i].x, samples->samples[i].x);
        EXPECT_EQ(serial[i].y, samples->samples[i].y);
        EXPECT_EQ(serial[i].z, samples->samples[i].z);
    }
    auto const& timing = preview.timing();
    EXPECT_EQ(timing.outcome, core::BackgroundOutcome::Accepted);
    EXPECT_EQ(timing.input_bytes, sizeof(NavigationInputs) + sizeof(bool));
    std::cout << "Navigation input bytes " << timing.input_bytes << ", wait/execution/completion age ns " << timing.wait.count() << "/"
              << timing.execution.count() << "/" << timing.completion_age.count() << ", serial/wall/coordination ns "
              << std::chrono::nanoseconds(serial_elapsed).count() << "/" << std::chrono::nanoseconds(elapsed).count() << "/"
              << (elapsed - timing.execution).count() << '\n';
    EXPECT_THROW((void)preview.take(inputs), std::logic_error);
    NavigationJob bake(inputs, true);
    auto const    result = bake.take(inputs);
    ASSERT_TRUE(result && result->document && result->document->navigation->bake);
    EXPECT_EQ(result->document->navigation->bake->heights.size(), samples->sample_count);
    EXPECT_FALSE(inputs.document->navigation->bake);
    auto malformed = std::make_shared<scene::SceneDocument>(*inputs.document);
    malformed->navigation->cell_m = 0;
    inputs.document = malformed;
    NavigationJob failed(inputs, false);
    EXPECT_THROW((void)failed.take(inputs), std::invalid_argument);
    EXPECT_EQ(failed.timing().outcome, core::BackgroundOutcome::Failed);
}

TEST(EditorNavigationJob, SupersededFailureCannotReachReplacementWorld) {
    auto inputs = navigation_inputs();
    auto malformed = std::make_shared<scene::SceneDocument>(*inputs.document);
    malformed->navigation->cell_m = 0;
    inputs.document = malformed;
    NavigationJob old(inputs, false);
    auto const    deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!old.ready(inputs)) {
        ASSERT_LT(std::chrono::steady_clock::now(), deadline);
        std::this_thread::yield();
    }
    auto newer = navigation_inputs();
    ++newer.generation;
    EXPECT_FALSE(old.take(newer));
    EXPECT_EQ(old.timing().outcome, core::BackgroundOutcome::Canceled);
    NavigationJob fresh(newer, false);
    EXPECT_TRUE(fresh.take(newer));
}

TEST(EditorNavigationJob, PublishesOnlyTheBakeBackToLinkedAuthoredInputs) {
    auto                 inputs = navigation_inputs();
    auto                 catalog = std::make_shared<assets::AssetDatabase>(*inputs.catalog);
    auto                 document = std::make_shared<scene::SceneDocument>(*inputs.document);
    scene::SceneDocument child;
    scene::create_entity(child, *catalog, scene::EntityTemplate::PointLight, {});
    auto const source = catalog->create("Lamp", assets::SceneAsset{child});
    auto const placement = scene::place_scene_instance(*document, *catalog, source);
    inputs.document = document;
    inputs.catalog = catalog;
    NavigationJob job(inputs, true);
    auto const    result = job.take(inputs);
    ASSERT_TRUE(result && result->document);
    EXPECT_FALSE(result->document->scene_projection);
    EXPECT_EQ(result->document->size(), document->size());
    EXPECT_TRUE(result->document->has<scene::LinkedSceneInstance>(placement));
    EXPECT_TRUE(scene::current_navigation(*result->document, *catalog));
    EXPECT_FALSE(document->navigation->bake);
    auto changed = *catalog;
    scene::create_entity(child, changed, scene::EntityTemplate::Box, {});
    changed.replace(source, assets::SceneAsset{child});
    EXPECT_FALSE(scene::current_navigation(*result->document, changed));
}

TEST(EditorNavigationJob, RejectsOverlapUntilCanceledWorkerIsDrained) {
    auto const                     inputs = navigation_inputs();
    std::unique_ptr<NavigationJob> slot;
    NavigationJob::submit(slot, inputs, true);
    EXPECT_THROW(NavigationJob::submit(slot, inputs, false), std::invalid_argument);
    EXPECT_TRUE(slot->bake);
    slot->cancel();
    EXPECT_THROW(NavigationJob::submit(slot, inputs, false), std::invalid_argument);
    EXPECT_FALSE(slot->take(inputs));
    slot.reset();
    NavigationJob::submit(slot, inputs, false);
    EXPECT_TRUE(slot->take(inputs));
}

TEST(EditorNavigationJob, RejectsCanceledAndStaleResultsEvenAfterUndo) {
    auto const inputs = navigation_inputs();
    auto const stale = [&](NavigationInputs next) {
        NavigationJob job(inputs, true);
        static_cast<void>(job.ready(next));
        EXPECT_TRUE(job.canceled());
        EXPECT_FALSE(job.take(inputs));
    };
    auto next = inputs;
    ++next.view;
    stale(next);
    next = inputs;
    ++next.generation;
    stale(next);
    next = inputs;
    next.document = std::make_shared<scene::SceneDocument>(*inputs.document);
    stale(next);
    next = inputs;
    next.catalog = std::make_shared<assets::AssetDatabase>(*inputs.catalog);
    stale(next);
    NavigationJob explicit_cancel(inputs, false);
    explicit_cancel.cancel();
    EXPECT_FALSE(explicit_cancel.take(inputs));
    EXPECT_EQ(explicit_cancel.timing().outcome, core::BackgroundOutcome::Canceled);
    NavigationJob publication_race(inputs, false);
    EXPECT_FALSE(publication_race.take(next));
}

TEST(EditorNavigationJob, DestructionDrainsTheWorkerBeforeReleasingItsInputs) {
    auto       inputs = navigation_inputs();
    auto const document = std::weak_ptr(inputs.document);
    auto const catalog = std::weak_ptr(inputs.catalog);
    {
        NavigationJob job(inputs, true);
        inputs = {};
        EXPECT_FALSE(document.expired());
        EXPECT_FALSE(catalog.expired());
    }
    EXPECT_TRUE(document.expired());
    EXPECT_TRUE(catalog.expired());
}
} // namespace
