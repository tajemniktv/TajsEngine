#include "engine/assets/native_asset_store.h"
#include "engine/scene/components.h"
#include "engine/scene/evaluated_world.h"
#include "engine/scene/native_project.h"
#include "engine/scene/project_authoring.h"

#include <algorithm>
#include <array>
#include <fstream>
#include <iostream>
#include <stdexcept>

namespace {

namespace fs = std::filesystem;
namespace assets = tajs::assets;
namespace scene = tajs::scene;

void require(bool condition, const char *message) {
    if (!condition) throw std::runtime_error(message);
}

template<class Operation>
void expect_failure(Operation operation, std::string_view error_text) {
    try {
        operation();
    } catch (const std::exception &error) {
        if (std::string_view(error.what()).find(error_text) == std::string_view::npos) throw;
        return;
    }
    throw std::runtime_error("An invalid project operation succeeded.");
}

void write_text(const fs::path &path, std::string_view text) {
    std::ofstream out(path, std::ios::binary);
    if (!(out << text) || !out.flush()) throw std::runtime_error("Could not write recovery fixture.");
}

std::shared_ptr<const assets::MeshAsset> triangle() {
    assets::MeshAsset mesh;
    mesh.min = {-1, 0, 0};
    mesh.max = {1, 1, 0};
    mesh.vertices = {{{-1, 0, 0}}, {{1, 0, 0}}, {{0, 1, 0}}};
    mesh.indices = {0, 1, 2};
    return std::make_shared<const assets::MeshAsset>(std::move(mesh));
}

void run(const fs::path &base) {
    const auto root = fs::absolute(base / fs::path(assets::asset_id_string(assets::new_asset_id())));
    const auto descriptor = root / L"Recovery.tproject";
    scene::create_native_project(descriptor, "Recovery");
    scene::NativeProject project(descriptor);
    auto &store = project.asset_store();
    assets::AssetDatabase draft;
    const auto material = draft.create("Surface", assets::MaterialAsset{});
    const auto mesh = draft.create("Triangle", assets::StaticMeshAsset{{{triangle(), 0}}, {{"Main", material, "surface", {}}}});
    const auto level = project.read_level(project.startup_level());
    auto edited = level.level;
    ++edited.revision;
    scene::place_mesh(edited.document, mesh, "Placed triangle");
    const auto level_write = project.level_write(level.path, edited, &level);
    const std::array assets_to_save{
        assets::NativeAssetWrite{*draft.find(material), std::nullopt, {}},
        assets::NativeAssetWrite{*draft.find(mesh), std::nullopt, {}},
    };
    store.write(assets_to_save, std::span(&level_write, 1));

    const auto copy = store.duplicate(mesh, 1, "Triangle copy");
    require(copy != mesh && store.load(copy).dependencies() == std::vector{material},
            "Duplicate did not get its own identity with the same material reference.");
    const auto old_path = store.find(mesh)->path;
    store.move(mesh, 1, L"Content/Moved");
    require(!fs::exists(old_path) && fs::exists(store.find(mesh)->path), "Move only changed index metadata.");
    expect_failure([&] { store.move(mesh, 1, L"Content/Invalid"); }, "revision");
    expect_failure([&] { store.erase(material, 1); }, "refer");
    expect_failure([&] { store.erase(mesh, 2, [&](auto id) { project.check_level_references(id); }); }, "level refers");

    const auto published = store.find(mesh)->path;
    const auto journal = root / L".tajs-native-transaction";
    fs::create_directory(journal);
    const auto relative = published.lexically_relative(root).generic_string();
    write_text(journal / L"journal", "tajs_native_transaction 1\n\"" + relative + "\" \"" + relative +
               "\"\n\"\" \"Content/Partial.tasset\"\n");
    fs::rename(published, journal / L"old-0");
    write_text(published, "partially published replacement");
    write_text(root / L"Content/Partial.tasset", "partially published create");

    scene::NativeProject reopened(descriptor);
    require(!fs::exists(journal) && !fs::exists(root / L"Content/Partial.tasset") &&
            reopened.asset_store().load(mesh).revision == 2,
            "Reopening did not recover an interrupted multi-file save.");
    const auto opened = scene::open_level(descriptor);
    const auto placement = std::ranges::find(opened.document.objects, "Placed triangle", &scene::SceneObject::name);
    const auto evaluated = scene::evaluate_world(opened.document, opened.assets);
    require(placement != opened.document.objects.end() && evaluated.sections.size() == 1 &&
            evaluated.sections.front().mesh->indices == std::vector<std::uint32_t>{0, 1, 2},
            "The closed level lost the geometry of an independently moved asset.");

    auto &reopened_store = reopened.asset_store();
    auto updated = reopened_store.load(mesh);
    auto renamed_slots = *updated.get<assets::StaticMeshAsset>();
    renamed_slots.slots.front().name = "Renamed surface";
    updated.payload = std::make_shared<const assets::AssetPayload>(std::move(renamed_slots));
    ++updated.revision;
    auto authored = reopened.read_level(level.path);
    auto revised_level = authored.level;
    ++revised_level.revision;
    scene::set_material_slot(revised_level.document, placement->id, "surface", material);
    const auto revised_write = reopened.level_write(authored.path, revised_level, &authored);
    const auto revised_mesh = assets::NativeAssetWrite{updated, 2, {}};
    reopened_store.write(std::span(&revised_mesh, 1), std::span(&revised_write, 1));
    const auto final = scene::open_level(descriptor);
    const auto final_world = scene::evaluate_world(final.document, final.assets);
    const auto entity = std::ranges::find(final.document.objects, placement->id, &scene::SceneObject::id);
    require(entity != final.document.objects.end() && entity->components.mesh_renderer->materials.front().slot == "surface" &&
            final_world.sections.size() == 1,
            "Renaming a material slot label invalidated its placement assignment.");

    fs::rename(root / L"Bulk", root / L"offline-bulk");
    const auto index_only = reopened_store.load_catalog();
    const auto *metadata = index_only.find(mesh);
    require(metadata && metadata->kind() == assets::AssetKind::StaticMesh && metadata->dependencies() == std::vector{material},
            "The native catalog opened unrelated authored bulk during metadata discovery.");
    expect_failure([&] { static_cast<void>(metadata->get<assets::StaticMeshAsset>()); }, "bulk");
    fs::rename(root / L"offline-bulk", root / L"Bulk");

    auto revisions = scene::project_asset_revisions(reopened);
    const auto saved_assets = reopened_store.load_catalog();
    auto removed_assets = saved_assets;
    removed_assets.erase(mesh);
    expect_failure([&] { scene::write_project_changes(reopened, saved_assets, removed_assets, revisions); },
                   "authored level refers");

    const auto saved_level = reopened.read_level(authored.path);
    auto removed_level = saved_level.level;
    ++removed_level.revision;
    scene::remove_entity(removed_level.document, placement->id);
    const auto removed_write = reopened.level_write(saved_level.path, removed_level, &saved_level);
    scene::write_project_changes(reopened, saved_assets, removed_assets, revisions, std::span(&removed_write, 1));
    require(!reopened_store.find(mesh), "Removing the final level reference in the same save should allow deletion.");

    const auto committed_removal = reopened.read_level(saved_level.path);
    auto restored_level = saved_level.level;
    restored_level.revision = committed_removal.level.revision + 1;
    const auto restored_write = reopened.level_write(saved_level.path, restored_level, &committed_removal);
    scene::write_project_changes(reopened, removed_assets, saved_assets, revisions, std::span(&restored_write, 1));
    const auto restored = scene::open_level(descriptor);
    require(reopened_store.load(mesh).revision == saved_assets.find(mesh)->revision + 1 &&
                scene::evaluate_world(restored.document, restored.assets).sections.size() == 1,
            "Restoring an authored revision should bring back its stable asset identity with a newer saved revision.");
}

} // namespace

int wmain(int argc, wchar_t **argv) {
    try {
        if (argc != 2) throw std::invalid_argument("Expected the test scratch directory.");
        run(argv[1]);
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
