#include "tests/support/environment.h"
#include "editor/content_browser.h"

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

    assets::AssetDatabase database;
    auto const            material = database.create("Rough Surface", assets::MaterialAsset{});
    auto const            level_id = assets::new_asset_id();
    std::array const      levels{assets::NativeAssetEntry{.metadata = {.id = level_id, .name = "Shop", .revision = 1}, .path = level_path}};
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
