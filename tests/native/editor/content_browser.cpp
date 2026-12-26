#include "tests/support/environment.h"
#include "editor/content_browser.h"
#include "engine/core/tasks.h"
#include "editor/asset_import.h"
#include <thread>
#include "editor/editor_project.h"
#include "engine/scene/scene_instances.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace tajs;
namespace fs = std::filesystem;

using tajs::test::require;

void content_entries(fs::path const& root) {
    auto const nested = root / "Materials";
    auto const note = root / "Notes.txt";
    auto const material_path = nested / "rough.tasset";
    auto const level_path = root / "Shop.tscene";
    fs::create_directories(nested);
    std::ofstream(note) << "fixture";
    std::ofstream(material_path) << "represented by the catalog";
    std::ofstream(level_path) << "represented by the catalog";

    assets::AssetDatabase  database;
    auto const             material = database.create("Rough Surface", assets::MaterialAsset{});
    auto const             level_id = assets::new_asset_id();
    std::array const       levels{assets::NativeAssetEntry{
        .metadata = {.id = level_id, .kind = assets::AssetKind::Scene, .name = "Shop", .revision = 1}, .path = level_path}};
    editor::ContentBrowser browser;
    auto const             unmounted = browser.entries(database);
    require(unmounted.size() == 1 && unmounted.front().id == material,
            "unsaved assets use the same browser before the project has a content root");
    browser.set_project({root}, {{material, material_path}}, level_id);
    browser.set_scenes(levels);
    using enum editor::ContentEntryKind;
    auto entries = browser.entries(database);
    require(entries.size() == 3 && entries.front().kind == Folder, "browse shows nested folders first and deduplicates native files");
    auto const level = std::ranges::find(entries, level_id, &editor::ContentEntry::id);
    require(level != entries.end() && level->kind == Scene && level->subtitle == L"Startup Scene", "Scene catalog supplies its identity");
    browser.set_search(L"sUrFaCe");
    entries = browser.entries(database);
    require(entries.size() == 1 && entries.front().id == material && entries.front().kind == Asset,
            "search finds typed entries below the current folder");
    browser.set_search({});
    browser.set_filter(editor::ContentFilter::Materials);
    entries = browser.entries(database);
    require(entries.size() == 1 && entries.front().path == nested, "filtered browsing retains folders and suppresses unrelated rows");
    require(browser.navigate(nested) && !browser.navigate(root.parent_path()), "navigation stays inside the project content root");
    entries = browser.entries(database);
    require(entries.size() == 1 && entries.front().id == material, "folder navigation shows the typed asset");
    require(browser.expanded(root) && std::ranges::contains(browser.child_folders(root), nested), "folder tree shows the current branch");
    require(browser.navigate_history(false) && browser.folder() == root && browser.navigate_history(true) && browser.folder() == nested,
            "history traverses visited folders in both directions");

    auto const                     identity = entries.front().selection();
    editor::ContentSelection const folder = nested;
    editor::ContentSelection const file = note;
    auto const                     order = std::array{folder, identity, file};
    browser.select(folder, order, false, false);
    browser.select(file, order, true, false);
    EXPECT_EQ(browser.selected_entries(order), (std::vector<bool>{true, false, true}));
    browser.select(identity, {}, false, false);
    browser.scroll() = 25.F;
    browser.set_search(L"surface");
    EXPECT_FLOAT_EQ(browser.scroll(), 0.F);
    EXPECT_TRUE(browser.selected(identity));
    browser.set_search({});
    browser.scroll() = 25.F;
    browser.set_filter(editor::ContentFilter::All);
    EXPECT_FLOAT_EQ(browser.scroll(), 0.F);
    EXPECT_TRUE(browser.selected(identity));
    browser.scroll() = 12.F;
    auto const moved = root / "Moved";
    fs::rename(nested, moved);
    browser.remap(nested, moved);
    browser.set_project({root}, {{material, moved / material_path.filename()}}, level_id);
    entries = browser.entries(database);
    require(browser.folder() == moved && browser.selected(identity) && browser.scroll() == 12.F,
            "folder moves preserve current location and selection");
    require(entries.size() == 1 && entries.front().id == material, "moving keeps the persistent asset identity in the browser");
    require(browser.navigate_history(false) && browser.navigate_history(true) && browser.folder() == moved,
            "history follows renamed folders");
    require(browser.navigate_history(false) && browser.navigate(moved) && !browser.navigate_history(true),
            "a new visit after going back discards forward history");
    browser.select(identity, {}, false, false);
    auto const selected = browser.single_selection();
    browser.reset_selection();
    require(selected == identity && !browser.single_selection(), "single selection snapshots survive selection changes");
    fs::rename(moved, nested);
}
} // namespace

TEST(EditorContentBrowser, ReusesRowsUntilCatalogOrQueryChanges) {
    assets::AssetDatabase  database;
    auto const             a = database.create("First", assets::MaterialAsset{});
    auto const             b = database.create("Second", assets::MaterialAsset{});
    editor::ContentBrowser browser;
    auto const             initial = browser.view(database);
    ASSERT_EQ(initial->order.size(), 2U);
    browser.scroll() = 25.F;
    browser.set_grid(true);
    browser.set_thumbnail_width(200.F);
    browser.select(initial->order.front(), initial->order, false, false);
    EXPECT_EQ(browser.view(database), initial);
    EXPECT_EQ(*browser.selected_indices(), (std::vector<std::size_t>{0}));
    browser.reverse_sort();
    auto const reversed = browser.view(database);
    EXPECT_EQ(reversed->entries.front().id, b);
    EXPECT_EQ(*browser.selected_indices(), (std::vector<std::size_t>{1}));
    browser.set_search(L"Second");
    EXPECT_EQ(browser.view(database)->order.size(), 1U);
    EXPECT_TRUE(browser.selected_indices()->empty());
    browser.set_search({});
    browser.set_filter(editor::ContentFilter::Meshes);
    EXPECT_TRUE(browser.view(database)->entries.empty());
    browser.set_filter(editor::ContentFilter::All);
    static_cast<void>(database.create("Third", assets::MaterialAsset{}));
    browser.invalidate_view();
    EXPECT_EQ(browser.view(database)->entries.size(), 3U);
    EXPECT_EQ(initial->entries.front().id, a);
    browser.show_engine_content(true);
    EXPECT_TRUE(std::ranges::none_of(browser.view(database)->entries, [a](auto const& entry) { return entry.id == a; }));
}

TEST(EditorContentBrowser, Contracts) {
    tajs::test::TestDirectory temp;
    content_entries(fs::absolute(temp.path()));
}

TEST(EditorContentBrowser, ReconcilesExternalDeletesAndRestoresMissingReferences) {
    test::TestDirectory   temp;
    auto const            descriptor = fs::absolute(temp.path()) / L"Browser.tproject";
    assets::AssetDatabase catalog;
    auto const            loose = catalog.create("Discard", assets::MaterialAsset{}, L"Levels");
    auto const            kept = catalog.create("Keep", assets::MaterialAsset{}, L"Levels");
    auto const            source = catalog.create("Terrain", assets::SceneAsset{scene::create_default_scene()}, L"Levels/Old/Terrain");
    auto const            linked = [&](char const* name, assets::AssetId child) {
        auto document = scene::create_default_scene();
        scene::place_scene_instance(document, catalog, child);
        return catalog.create(name, assets::SceneAsset{std::move(document)}, L"Levels");
    };
    auto const parent = linked("Parent", source);
    auto const startup = linked("Startup", parent);
    scene::create_native_project(descriptor, "Browser", catalog, startup);
    editor::EditorProject project;
    ASSERT_EQ(project.open(descriptor).level, startup);
    auto const             root = project.session().project()->content_mounts().front();
    auto const             levels = root / L"Levels";
    auto const             removed = levels / L"Old";
    auto const             nested = removed / L"Terrain";
    editor::ContentBrowser browser;
    auto const             publish = [&] {
        project.refresh_scenes();
        browser.set_scenes(project.scenes());
        browser.set_project({root}, project.content_paths(), startup);
    };
    publish();
    ASSERT_TRUE(browser.navigate(levels));
    ASSERT_TRUE(std::ranges::contains(browser.child_folders(levels), removed));
    ASSERT_TRUE(browser.navigate(nested));
    ASSERT_EQ(browser.view(*project.session().database())->entries.at(0).id, source);
    auto const                  original = project.session().project()->asset_store().find(parent)->manifest;
    auto const                  source_path = project.session().project()->asset_store().find(source)->path;
    tajs::project::CatalogWrite damage(descriptor, false, tajs::project::ObjectReader(descriptor).snapshot(true).generation);
    damage.erase(assets::asset_id_string(loose));
    damage.erase(assets::asset_id_string(source));
    damage.commit();
    // The startup row still exists. Reopening its descriptor must observe
    // the lost transitive dependency even before an explicit browser refresh.
    auto const attempt = project.open(descriptor);
    EXPECT_TRUE(attempt.missing_startup);
    EXPECT_FALSE(attempt.level);
    auto const changed = project.refresh();
    EXPECT_TRUE(std::ranges::contains(changed.documents, startup, &scene::DocumentKey::id));
    publish();
    EXPECT_EQ(browser.folder(), levels);
    EXPECT_FALSE(browser.navigate(nested));
    EXPECT_TRUE(browser.navigate_history(false));
    EXPECT_EQ(browser.folder(), root);
    ASSERT_TRUE(browser.navigate_history(true));
    ASSERT_EQ(browser.folder(), levels);
    auto const verify = [&](editor::EditorProject& opened, editor::ContentBrowser& view) {
        EXPECT_TRUE(view.child_folders(levels).empty());
        auto const& database = *opened.session().database();
        EXPECT_FALSE(database.find(loose));
        EXPECT_FALSE(database.find(source));
        EXPECT_FALSE(database.find(startup));
        EXPECT_FALSE(opened.session().dirty());
        auto const& store = opened.session().project()->asset_store();
        ASSERT_NE(store.find(startup), nullptr);
        EXPECT_EQ(store.find(startup)->missing_dependency, source);
        EXPECT_EQ(store.find(parent)->manifest, original);
        EXPECT_THROW(static_cast<void>(store.load_catalog()), std::invalid_argument);
        auto const snapshot = view.view(database);
        EXPECT_EQ(snapshot->entries.size(), 3U);
        EXPECT_TRUE(std::ranges::contains(snapshot->entries, kept, &editor::ContentEntry::id));
        EXPECT_EQ(std::ranges::count(snapshot->entries, editor::ContentEntryKind::Unavailable, &editor::ContentEntry::kind), 2);
        view.set_search(L"Terrain");
        EXPECT_TRUE(view.view(database)->entries.empty());
        view.set_search(L"Missing dependency");
        EXPECT_EQ(view.view(database)->entries.size(), 2U);
        view.set_search({});
        EXPECT_FALSE(fs::exists(removed));
    };
    verify(project, browser);
    editor::EditorProject reopened;
    EXPECT_TRUE(reopened.open(descriptor).missing_startup);
    editor::ContentBrowser fresh;
    reopened.refresh_scenes();
    fresh.set_scenes(reopened.scenes());
    fresh.set_project({root}, reopened.content_paths(), startup);
    ASSERT_TRUE(fresh.navigate(levels));
    verify(reopened, fresh);
    auto const restore = assets::NativeAssetWrite{*catalog.find(source), {}, source_path};
    scene::NativeProject(descriptor).write(std::span(&restore, 1));
    reopened.refresh();
    EXPECT_EQ(reopened.open(descriptor).level, startup);
    EXPECT_NE(reopened.session().database()->find(source), nullptr);
}

TEST(EditorContentBrowser, VirtualFoldersWorkWithoutPhysicalDirectories) {
    test::TestDirectory    temp;
    auto const             root = fs::absolute(temp.path());
    auto const             folder = root / L"Missing";
    assets::AssetDatabase  catalog;
    auto const             id = catalog.create("Draft", assets::MaterialAsset{});
    editor::ContentBrowser browser;
    browser.set_project({root}, {{id, folder / L"Item.tasset"}}, {});
    EXPECT_TRUE(browser.navigate(folder));
    EXPECT_EQ(browser.view(catalog)->entries.at(0).id, id);
    ASSERT_TRUE(browser.navigate(root));
    browser.set_project({root}, {{id, folder / L"Item.tasset"}}, {});
    EXPECT_TRUE(std::ranges::contains(browser.child_folders(root), folder));
    EXPECT_TRUE(browser.navigate(folder));
    ASSERT_EQ(browser.view(catalog)->entries.at(0).id, id);
    EXPECT_FALSE(fs::exists(folder));
}

TEST(EditorContentBrowser, DraftMovesClaimTheSavedFileUntilDiscarded) {
    test::TestDirectory   temp;
    auto const            descriptor = fs::absolute(temp.path()) / L"Draft.tproject";
    assets::AssetDatabase catalog;
    auto const            material = catalog.create("Original", assets::MaterialAsset{}, L"Before");
    auto const            scene_id = catalog.create("Main", assets::SceneAsset{scene::create_default_scene()});
    scene::create_native_project(descriptor, "Draft", catalog, scene_id);
    editor::EditorProject project;
    ASSERT_EQ(project.open(descriptor).level, scene_id);
    auto&      session = project.session();
    auto const root = session.project()->content_mounts().front();
    auto const original = session.project()->asset_store().find(material)->path;
    auto       draft = std::make_shared<assets::AssetDatabase>(*session.database());
    draft->rename(material, "Renamed");
    draft->move(material, L"After");
    session.commit({.database = draft});

    editor::ContentBrowser browser;
    browser.set_project({root}, project.content_paths(), scene_id);
    ASSERT_FALSE(fs::exists(original));
    ASSERT_TRUE(browser.navigate(original.parent_path()));
    EXPECT_TRUE(browser.view(*session.database())->entries.empty());
    ASSERT_TRUE(browser.navigate(root));
    browser.set_search(original.filename().wstring());
    EXPECT_TRUE(browser.view(*session.database())->entries.empty());
    browser.set_search(L"Renamed");
    auto const matches = browser.view(*session.database());
    ASSERT_EQ(matches->entries.size(), 1U);
    EXPECT_EQ(matches->entries.front().id, material);
    EXPECT_EQ(matches->entries.front().path.parent_path(), root / L"After");
    EXPECT_FALSE(fs::exists(root / L"After"));

    session.discard({scene::DocumentKind::Asset, material});
    browser.set_project({root}, project.content_paths(), scene_id);
    EXPECT_TRUE(browser.view(*session.database())->entries.empty());
    browser.set_search({});
    EXPECT_FALSE(browser.navigate(root / L"After"));
    ASSERT_TRUE(browser.navigate(original.parent_path()));
    auto const restored = browser.view(*session.database());
    ASSERT_EQ(restored->entries.size(), 1U);
    EXPECT_EQ(restored->entries.front().id, material);
    EXPECT_EQ(restored->entries.front().path, original);
}

TEST(EditorContentBrowser, ImportChecksProjectAndTargetWhileRebasingUnrelatedEdits) {
    test::TestDirectory temp;
    auto const          source = fs::absolute(temp.path()) / "Triangle.obj";
    std::ofstream(source) << "o Triangle\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
    scene::ProjectAuthoringSession session;
    editor::AssetImport            reader;
    editor::ImportRequest          request{.source = source};
    // CTest owns the timeout. Reader scheduling latency isn't a correctness assertion.
    auto const wait_for_reader = [&] {
        while (!reader.ready())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    editor::AssetImport::RetiredReads retired;
    ASSERT_TRUE(reader.begin(session, 0, request));
    reader.retire(retired);
    EXPECT_FALSE(reader.pending());
    EXPECT_EQ(retired.size(), 1U);
    ASSERT_TRUE(reader.begin(session, 1, request));
    wait_for_reader();
    EXPECT_FALSE(reader.take(session, 2));
    EXPECT_TRUE(session.database()->records().empty());

    ASSERT_TRUE(reader.begin(session, 2, request));
    auto       draft = std::make_shared<assets::AssetDatabase>(*session.database());
    auto const material = draft->create("Authored", assets::MaterialAsset{});
    session.commit({.database = draft});
    wait_for_reader();
    std::atomic_size_t progress{};
    auto               stage = session.stage_import();
    auto const         imported = editor::write_import(stage, 2, reader, {}, nullptr, false, progress);
    EXPECT_EQ(session.database()->find(imported.selected), nullptr);
    // The append touches the same page as an unrelated edit on the owner.
    auto concurrent = std::make_shared<assets::AssetDatabase>(*session.database());
    concurrent->rename(material, "Still editing");
    session.commit({.database = concurrent});
    session.accept_import(std::move(stage));
    EXPECT_EQ(session.database()->find(material)->name, "Still editing");
    session.restore(scene::HistoryDirection::Undo);
    EXPECT_EQ(session.database()->find(imported.selected), nullptr);
    EXPECT_EQ(session.database()->find(material)->name, "Still editing");
    session.restore(scene::HistoryDirection::Redo);
    EXPECT_EQ(progress.load(), 1U);
    ASSERT_TRUE(imported.selected);
    ASSERT_NE(session.database()->find(material), nullptr);

    request.existing = imported.selected;
    ASSERT_TRUE(reader.begin(session, 2, request));
    draft = std::make_shared<assets::AssetDatabase>(*session.database());
    auto copy = *draft->find(imported.selected)->get<assets::SceneAsset>();
    draft->replace(imported.selected, std::move(copy));
    session.commit({.database = draft});
    wait_for_reader();
    EXPECT_THROW(static_cast<void>(reader.take(session, 2)), std::runtime_error);
    EXPECT_EQ(session.database(), draft);
}

TEST(EditorContentBrowser, ReviewedImportRebasesOnlyUnrelatedEdits) {
    test::TestDirectory temp;
    auto const          descriptor = fs::absolute(temp.path()) / "Review.tproject";
    scene::create_native_project(descriptor, "Review");
    editor::EditorProject project;
    project.open(descriptor);
    auto&      session = project.session();
    auto       initial = std::make_shared<assets::AssetDatabase>(*session.database());
    auto const borrowed = initial->create("Existing", assets::MaterialAsset{});
    auto const other = initial->create("Other", assets::MaterialAsset{});
    session.commit({.database = initial});
    auto const          generation = project.generation();
    auto const          source = test::fixtures() / "rendering/Sources/Textured.gltf";
    editor::AssetImport reader;
    ASSERT_TRUE(reader.begin(session, generation, {.source = source}));
    while (!reader.ready())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::atomic_size_t progress{};
    auto               stage = session.stage_import();
    auto               review = editor::write_import(stage, generation, reader, {}, nullptr, false, progress);
    ASSERT_TRUE(review.needs_choice);
    auto draft = std::make_shared<editor::ImportDraft>(std::move(*review.draft));
    draft->proposal->decisions["map:material:name:Painted metal"] = assets::asset_id_string(borrowed);
    review = editor::write_import(stage, generation, reader, {}, draft, false, progress);
    ASSERT_TRUE(review.needs_choice);
    draft = std::make_shared<editor::ImportDraft>(std::move(*review.draft));
    ASSERT_FALSE(draft->proposal->review.blocked());
    draft->approved = true;
    auto rename = [&](assets::AssetId id) {
        auto changed = std::make_shared<assets::AssetDatabase>(*session.database());
        changed->rename(id, "Updated");
        session.commit({.database = changed});
        stage = session.stage_import();
    };
    rename(borrowed);
    EXPECT_THROW(editor::write_import(stage, generation, reader, {}, draft, false, progress), std::runtime_error);
    session.restore(scene::HistoryDirection::Undo);
    rename(other);
    auto const accepted = editor::write_import(stage, generation, reader, {}, draft, false, progress);
    ASSERT_TRUE(accepted.selected);
    session.accept_import(std::move(stage));
    EXPECT_EQ(session.database()->find(other)->name, "Updated");
    EXPECT_EQ(session.database()->find(borrowed)->name, "Existing");
    session.restore(scene::HistoryDirection::Undo);
    EXPECT_FALSE(session.database()->find(accepted.selected));
    EXPECT_EQ(session.database()->find(other)->name, "Updated");
    EXPECT_TRUE(session.database()->find(borrowed)->shares_payload(*initial->find(borrowed)));
}

TEST(EditorContentBrowser, StandaloneImageReviewRejectsStaleApprovalAndBatchRefresh) {
    test::TestDirectory temp;
    auto const          root = fs::absolute(temp.path());
    auto const          descriptor = root / "Images.tproject";
    scene::create_native_project(descriptor, "Images");
    editor::EditorProject project;
    project.open(descriptor);
    auto&      session = project.session();
    auto const generation = project.generation();
    auto const source = root / "Swatch.tga";
    // One top-left BGR texel.
    constexpr std::array<unsigned char, 21> image{0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 24, 32, 63, 127, 255};
    std::ofstream(source, std::ios::binary).write(reinterpret_cast<char const*>(image.data()), image.size());
    auto start = [&](editor::AssetImport& reader, assets::AssetId existing = {}) {
        ASSERT_TRUE(reader.begin(session, generation, {.source = source, .existing = existing}));
        while (!reader.ready())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    };
    editor::AssetImport reader;
    std::atomic_size_t  progress{};
    start(reader);
    auto stage = session.stage_import();
    auto review = editor::write_import(stage, generation, reader, {}, nullptr, false, progress);
    ASSERT_TRUE(review.needs_choice && review.draft && review.draft->proposal);
    auto draft = std::make_shared<editor::ImportDraft>(std::move(*review.draft));
    ASSERT_FALSE(draft->proposal->review.blocked());
    auto const id = draft->proposal->result.asset;
    EXPECT_FALSE(stage.database()->find(id));
    draft->approved = true;
    auto const accepted = editor::write_import(stage, generation, reader, {}, draft, false, progress);
    EXPECT_EQ(accepted.selected, id);
    session.accept_import(std::move(stage));
    ASSERT_NE(session.database()->find(id), nullptr);
    EXPECT_EQ(session.database()->find(id)->kind(), assets::AssetKind::Texture2D);

    start(reader, id);
    stage = session.stage_import();
    review = editor::write_import(stage, generation, reader, {}, nullptr, false, progress);
    ASSERT_TRUE(review.needs_choice && review.draft && review.draft->proposal);
    draft = std::make_shared<editor::ImportDraft>(std::move(*review.draft));
    ASSERT_FALSE(draft->proposal->review.blocked());
    draft->approved = true;
    auto changed = std::make_shared<assets::AssetDatabase>(*session.database());
    changed->rename(id, "Local swatch");
    session.commit({.database = changed});
    stage = session.stage_import();
    EXPECT_THROW(editor::write_import(stage, generation, reader, {}, draft, false, progress), std::runtime_error);

    std::array<editor::BatchRead, 1> batch{};
    start(batch.front().reader);
    auto const result = editor::write_import(stage, generation, reader, batch, nullptr, false, progress);
    EXPECT_FALSE(batch.front().error.empty());
    EXPECT_FALSE(result.selected);
    EXPECT_TRUE(result.save.empty());
    EXPECT_EQ(stage.database()->find(id)->name, "Local swatch");
}

TEST(EditorContentBrowser, BackgroundSavePreservesEditsUndoAndImportConflicts) {
    test::TestDirectory temp;
    auto const          descriptor = fs::absolute(temp.path()) / "Live.tproject";
    scene::create_native_project(descriptor, "Live");
    editor::EditorProject project;
    project.open(descriptor);
    auto&              session = project.session();
    auto               draft = std::make_shared<assets::AssetDatabase>(*session.database());
    auto               id = draft->create("Version A", assets::MaterialAsset{});
    scene::DocumentKey key{scene::DocumentKind::Asset, id};
    session.commit({.database = draft});
    // A rejected writer must not advance the baseline or publish the asset.
    std::promise<void> release;
    auto               gate = release.get_future().share();
    unsigned           admitted = 0;
    while (admitted < 1024 && core::try_schedule(core::Priority::Interactive, [gate]() noexcept { gate.wait(); }))
        ++admitted;
    ASSERT_LT(admitted, 1024U);
    EXPECT_THROW(static_cast<void>(project.begin_save(session.freeze_save(), std::vector{key})), std::runtime_error);
    release.set_value();
    EXPECT_TRUE(session.dirty(key));
    EXPECT_FALSE(scene::NativeProject(descriptor).asset_store().find(id));
    auto const deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (core::task_stats().outstanding && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    auto save = project.begin_save(session.freeze_save(), std::vector{key});
    auto stale = session.stage_import();
    auto change = [&](auto& owner, std::string name) {
        auto catalog = std::make_shared<assets::AssetDatabase>(*owner.database());
        catalog->rename(id, std::move(name));
        owner.commit({.database = catalog});
    };
    change(stale, "Reimported");
    change(session, "Version B");
    EXPECT_THROW(session.accept_import(std::move(stale)), std::runtime_error);
    auto saved = save.get();
    session.accept_save(std::move(*saved.snapshot), saved.receipt);
    EXPECT_EQ(session.database()->find(id)->name, "Version B");
    EXPECT_TRUE(session.dirty(key));
    EXPECT_EQ(session.unsaved_actions(), 1U);
    EXPECT_EQ(scene::NativeProject(descriptor).asset_store().load(id).name, "Version A");
    auto second = session.stage_save();
    session.restore(scene::HistoryDirection::Undo);
    auto next = second.save(key);
    session.accept_save(std::move(second), next);
    EXPECT_EQ(session.database()->find(id)->name, "Version A");
    EXPECT_TRUE(session.dirty(key));
    EXPECT_EQ(session.unsaved_actions(), 1U);
    EXPECT_EQ(scene::NativeProject(descriptor).asset_store().load(id).name, "Version B");
    session.restore(scene::HistoryDirection::Redo);
    EXPECT_FALSE(session.dirty(key));
    EXPECT_EQ(session.unsaved_actions(), 0U);
}

TEST(EditorContentBrowser, FailedGroupSavePreservesCommittedDrafts) {
    test::TestDirectory temp;
    auto const          root = fs::absolute(temp.path());
    auto const          descriptor = root / "Conflict.tproject";
    scene::create_native_project(descriptor, "Conflict");
    editor::EditorProject project;
    project.open(descriptor);
    auto&      session = project.session();
    auto const source = root / "Triangle.obj";
    std::ofstream(source) << "o Triangle\nv 0 0 0\nv 1 0 0\nv 0 1 0\nf 1 2 3\n";
    auto const collision = root / "Content" / "Triangle" / "Triangle.tscene";
    fs::create_directories(collision);
    editor::AssetImport              reader;
    std::array<editor::BatchRead, 2> group{};
    auto&                            slot = group.front();
    group.back().error = L"Unavailable source";
    ASSERT_TRUE(slot.reader.begin(session, project.generation(), {.source = source}));
    while (!slot.reader.ready())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    std::atomic_size_t progress{};
    auto               stage = session.stage_import();
    auto const         result = editor::write_import(stage, project.generation(), reader, group, nullptr, false, progress);
    session.accept_import(std::move(stage));
    EXPECT_TRUE(slot.error.empty());
    auto save = session.stage_save();
    EXPECT_THROW(static_cast<void>(save.save(result.save)), std::exception);
    ASSERT_TRUE(result.selected);
    EXPECT_TRUE(session.dirty({scene::DocumentKind::Scene, result.selected}));
    auto const paths = project.content_paths();
    EXPECT_TRUE(std::ranges::contains(paths, result.selected, &editor::ContentAssetPath::id));
    EXPECT_TRUE(fs::is_directory(collision));
}
