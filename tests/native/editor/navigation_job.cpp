#include "tests/support/environment.h"
#include "editor/navigation_job.h"
#include "engine/scene/authoring.h"

#include <stdexcept>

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
    NavigationJob preview(inputs, false);
    auto const    samples = preview.take(inputs);
    ASSERT_TRUE(samples);
    EXPECT_FALSE(samples->document);
    EXPECT_GT(samples->sample_count, 0U);
    EXPECT_EQ(samples->sample_count, samples->samples.size());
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
