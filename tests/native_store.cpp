#include "engine/assets/native_asset_store.h"
#include "engine/scene/components.h"
#include "engine/scene/native_project.h"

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
    const auto mesh = draft.create("Triangle", assets::StaticMeshAsset{{{triangle(), 0}}, {{"Main", material}}});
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
    const auto renderable = scene::read_native_scene(descriptor);
    require(renderable.objects.size() == 1 && renderable.objects.front().mesh &&
            renderable.objects.front().mesh->indices == std::vector<std::uint32_t>{0, 1, 2},
            "The closed level lost the geometry of an independently moved asset.");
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
