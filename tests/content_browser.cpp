#include "editor/content_browser.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {
using namespace tajs;
namespace fs = std::filesystem;

void require(bool accepted, char const* message) {
    if (!accepted) {
        throw std::runtime_error(message);
    }
}

void content_entries(fs::path const& root) {
    auto const nested = root / "Materials";
    auto const note = root / "Notes.txt";
    auto const material_path = nested / "rough.tasset";
    auto const level_path = root / "Shop.tlevel";
    fs::create_directories(nested);
    std::ofstream(note) << "fixture";
    std::ofstream(material_path) << "represented by the catalog";
    std::ofstream(level_path) << "represented by the catalog";

    assets::AssetDatabase  database;
    auto const             material = database.create("Rough Surface", assets::MaterialAsset{});
    auto const             level_id = assets::new_asset_id();
    std::array const       levels{scene::NativeLevelEntry{.metadata = {.id = level_id, .name = "Shop", .revision = 1}, .path = level_path}};
    editor::ContentBrowser browser;
    auto const             unmounted = browser.entries(database);
    require(unmounted.size() == 1 && unmounted.front().id == material,
            "unsaved assets use the same browser before the project has a content root");
    browser.set_project({root}, {{material, material_path}}, level_id);
    browser.set_levels(levels);
    using enum editor::ContentEntryKind;
    auto entries = browser.entries(database);
    require(entries.size() == 3 && entries.front().kind == Folder, "browse shows nested folders first and deduplicates native files");
    auto const level = std::ranges::find(entries, level_id, &editor::ContentEntry::id);
    require(level != entries.end() && level->kind == Level && level->subtitle == L"Startup Level", "Level catalog supplies its identity");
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

    auto const identity = entries.front().selection();
    browser.select(identity, {}, false, false);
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
    fs::rename(moved, nested);
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc != 2) {
            throw std::invalid_argument("A fixture directory is required.");
        }
        content_entries(fs::absolute(argv[1]));
        return 0;
    } catch (std::exception const& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
