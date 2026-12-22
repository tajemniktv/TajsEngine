#include "application/commands.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/project/native_project.h"
#include "engine/core/document_json.h"

#include <windows.h>
#include <io.h>
#include <fcntl.h>
#include <iostream>
#include <format>
#include <unordered_set>

namespace tajs::application {
namespace {
namespace fs = std::filesystem;
using namespace project::native_files;
using Json = document_json::Json;

// One-way import only. Never publish over an existing catalog or modify the source.
// Keep the exact original documents, including provenance and authored floating point text.
void convert(fs::path const& source, fs::path const& destination) {
    auto const root = source.parent_path();
    if (present(destination) || !scene::is_native_project(source) || !scene::is_native_project(destination) ||
        present(root / transaction_directory) || relative_to(destination, root))
        throw std::invalid_argument("Conversion needs a recovered source and a fresh destination outside the source.");
    auto const descriptor = read_text(source);
    auto const roots = Json::parse(descriptor).value("content_roots", std::vector<std::string>{"Content"});
    fs::create_directories(destination.parent_path());
    project::CatalogWrite writer(destination, true, 0);
    writer.descriptor(descriptor);
    std::unordered_set<std::string> seen;
    std::size_t                     count = 0;
    std::vector<fs::path>           folders;
    for (auto const& mount : roots) {
        auto const folder = project_path(root, utf8_path(mount));
        if (!present(folder))
            continue;
        for (auto const& item : fs::recursive_directory_iterator(folder)) {
            auto const& path = item.path();
            if (file_attributes(path) & FILE_ATTRIBUTE_REPARSE_POINT)
                throw std::runtime_error("Links cannot be migrated: " + path_text(path));
            if (item.is_directory()) {
                if (fs::is_empty(path))
                    folders.push_back(destination.parent_path() / path.lexically_relative(root));
                continue;
            }
            if (!item.is_regular_file() || (!scene::is_native_scene(path) && !same_path(path.extension(), L".tasset")))
                continue;
            try {
                auto const               document = read_text(path);
                std::string              summary;
                auto const               metadata = assets::inspect_native_asset(document, &summary);
                std::vector<std::string> objects;
                project::ObjectAccess    access(root);
                access.read = [&](std::string const& hash, std::uint64_t size) {
                    if (hash.size() != 64 || hash.find_first_not_of("0123456789abcdef") != std::string::npos)
                        throw std::runtime_error("Invalid bulk hash.");
                    auto const data = read_text(project_path(root, fs::path("Bulk") / (hash + ".bin")));
                    std::span  bytes(reinterpret_cast<std::uint8_t const*>(data.data()), data.size());
                    if (data.size() != size || assets::hash_asset_bytes(bytes) != hash)
                        throw std::runtime_error("Invalid source bulk " + hash);
                    if (seen.insert(hash).second)
                        writer.put(hash, bytes);
                    objects.push_back(hash);
                    return project::ObjectAccess::Bytes(bytes.begin(), bytes.end());
                };
                auto record = assets::decode_native_asset(document, access);
                if (record.id != metadata.id || record.dependencies() != metadata.dependencies)
                    throw std::runtime_error("Dependency mismatch.");
                writer.asset(path.lexically_relative(root), document, summary, objects);
                ++count;
            } catch (std::exception const& error) {
                throw std::runtime_error(path_text(path) + ": " + error.what());
            }
        }
    }
    writer.folders(folders);
    writer.commit();
    std::cout << count << " assets, " << seen.size() << " unique bulk objects\n";
}

void verify(fs::path const& file) {
    project::ObjectReader(file).verify();
    scene::NativeProject project(file);
    auto const&          store = project.asset_store();
    for (auto const& entry : store.entries()) {
        if (entry.missing_dependency)
            throw std::runtime_error("Missing dependency in " + path_text(entry.path));
    }
    if (project.descriptor().startup_scene)
        static_cast<void>(project.startup_scene());
    std::cout << "Verified " << store.entries().size() << " assets\n";
}
}
int run_storage(int argc, wchar_t** argv) {
    try {
        if (argc >= 3) {
            auto const command = std::wstring_view(argv[1]);
            auto const file = fs::absolute(argv[2]).lexically_normal();
            if (command == L"repair-sources" && argc == 5) {
                scene::NativeProject project(file);
                project.repair_source_paths(argv[3], argv[4]);
                return 0;
            }
            if (command == L"convert" && argc == 4) {
                convert(file, fs::absolute(argv[3]).lexically_normal());
                return 0;
            }
            if (command == L"verify" && argc == 3) {
                verify(file);
                return 0;
            }
            if (command == L"verify-meshes" && argc == 3) {
                scene::NativeProject project(file);
                auto const&          store = project.asset_store();
                std::size_t          meshes = 0, primitives = 0, failures = 0;
                std::size_t          canonical = 0, faces = 0, corners = 0;
                for (auto const& entry : store.entries()) {
                    if (entry.metadata.kind != assets::AssetKind::StaticMesh)
                        continue;
                    try {
                        auto const  record = store.load(entry.metadata.id);
                        auto const& mesh = *record.get<assets::StaticMeshAsset>();
                        primitives += mesh.primitives.size();
                        if (mesh.canonical) {
                            assets::verify_mesh_derivation(mesh);
                            ++canonical;
                            auto const counts = assets::mesh_element_counts(*mesh.canonical);
                            faces += counts.faces;
                            corners += counts.corners;
                        }
                        ++meshes;
                    } catch (std::exception const& error) {
                        std::cerr << path_text(entry.path) << " - " << error.what() << '\n';
                        ++failures;
                    }
                }
                std::cout << std::format("Verified {} meshes ({} primitives), {} failed.\n", meshes, primitives, failures);
                std::cout << std::format("Canonical geometry on {} meshes ({} faces, {} corners). {} indexed only.\n", canonical, faces,
                                         corners, meshes - canonical);
                return meshes && !failures ? 0 : 1;
            }
            if (command == L"compact" && argc == 3) {
                with_transaction_lock(file.parent_path(), [&] {
                    verify(file);
                    project::compact_catalog(file);
                    verify(file);
                });
                return 0;
            }
            if (command == L"object" && argc == 4) {
                auto const data = project::ObjectReader(file).read(path_text(argv[3]));
                _setmode(_fileno(stdout), _O_BINARY);
                std::cout.write(reinterpret_cast<char const*>(data.data()), static_cast<std::streamsize>(data.size()));
                return std::cout ? 0 : 1;
            }
            if (command == L"read" && argc == 3) {
                _setmode(_fileno(stdout), _O_BINARY);
                if (scene::is_native_project(file)) {
                    std::cout << project::ObjectReader(file).snapshot(true).descriptor;
                    return 0;
                }
                auto const owner = scene::find_native_project(file);
                if (!owner)
                    throw std::runtime_error("No owning project.");
                project::ObjectReader reader(*owner);
                auto const            snapshot = reader.snapshot();
                for (auto const& row : snapshot.rows)
                    if (same_path(owner->parent_path() / row.path, file)) {
                        std::cout << reader.text(row.manifest);
                        return 0;
                    }
                throw std::runtime_error("No such virtual asset.");
            }
            if (command == L"mesh-stream" && argc == 4) {
                // A diagnostic stream of decoded, indexed native geometry. Never
                // reinterpret project compression or pack layout in audit scripts.
                project::ObjectReader reader(file);
                auto const            importer = path_text(argv[3]);
                _setmode(_fileno(stdout), _O_BINARY);
                for (auto const& row : reader.snapshot().rows) {
                    auto const document = reader.text(row.manifest);
                    auto const metadata = assets::inspect_native_asset(document);
                    if (metadata.kind != assets::AssetKind::StaticMesh || !metadata.import_provenance ||
                        metadata.import_provenance->importer != importer)
                        continue;
                    auto const  record = assets::decode_native_asset(document, reader.access());
                    auto const& sections = record.get<assets::StaticMeshAsset>()->primitives;
                    std::cout << document.size() << ' ' << sections.size() << '\n' << document;
                    for (auto const& section : sections) {
                        auto const& mesh = *section.mesh;
                        std::cout << static_cast<unsigned>(mesh.topology) << ' ' << mesh.vertices.size() << ' ' << mesh.indices.size()
                                  << '\n';
                        auto write = [](auto const& stream) {
                            auto const data = std::as_bytes(std::span(stream.data(), stream.size()));
                            std::cout.write(reinterpret_cast<char const*>(data.data()), static_cast<std::streamsize>(data.size()));
                        };
                        write(mesh.vertices);
                        write(mesh.indices);
                        if (!std::cout)
                            return 1;
                    }
                }
                return 0;
            }
            if (command == L"documents" && argc == 3) {
                // A length-prefixed stream keeps large fixture inspections bounded
                // to one snapshot and one decoded document per process.
                project::ObjectReader reader(file);
                _setmode(_fileno(stdout), _O_BINARY);
                for (auto const& row : reader.snapshot().rows) {
                    auto const path = path_text(row.path);
                    auto const document = reader.text(row.manifest);
                    std::cout << path.size() << ' ' << document.size() << '\n' << path << document;
                    if (!std::cout)
                        return 1;
                }
                return 0;
            }
            if (command == L"paths" && argc == 3) {
                for (auto const& row : project::ObjectReader(file).snapshot().rows)
                    std::cout << path_text(file.parent_path() / row.path) << '\n';
                return 0;
            }
#ifdef TAJS_WITH_NATIVE_TESTS
            if (command == L"seed" && argc == 4) {
                scene::NativeProject                  project(file);
                assets::AssetDatabase                 db;
                std::vector<assets::NativeAssetWrite> writes;
                auto const                            count = std::stoul(argv[3]);
                for (std::size_t i = 0; i < count; ++i) {
                    auto const name = std::format("Material{:05}", i);
                    auto const id = db.create(name, assets::MaterialAsset{});
                    writes.push_back({*db.find(id), {}, project.content_mounts().front() / (name + ".tasset")});
                }
                project.write(writes);
                return 0;
            }
            if (command == L"fixture" && argc == 5) {
                scene::NativeProject         project(file);
                auto                         record = assets::decode_native_asset(read_text(argv[3]), project::ObjectReader(file).access());
                std::optional<std::uint64_t> expected;
                if (auto const* previous = project.asset_store().find(record.id)) {
                    expected = previous->metadata.revision;
                    record.revision = *expected + 1;
                }
                assets::NativeAssetWrite write{std::move(record), expected, argv[4]};
                project.write(std::span(&write, 1));
                return 0;
            }
            if (command == L"add" && argc >= 4) {
                scene::NativeProject                  project(file);
                std::vector<assets::NativeAssetWrite> writes;
                for (int i = 3; i < argc; ++i) {
                    auto const record = assets::decode_native_asset(read_text(argv[i]), {});
                    writes.push_back(
                        {record, {}, project.content_mounts().front() / assets::native_asset_filename(record.name, record.kind())});
                }
                project.write(writes);
                return 0;
            }
#endif
        }
        throw std::invalid_argument(
            "Usage: --storage verify|verify-meshes|compact|paths PROJECT, read VIRTUAL_PATH, object PROJECT SHA256, convert SOURCE TARGET");
    } catch (std::exception const& e) {
        std::cerr << "Storage: " << e.what() << '\n';
        return 1;
    }
}
}
