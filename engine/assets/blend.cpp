#include "engine/core/diagnostics/diagnostics.h"
#include "engine/assets/blend.h"
#include "engine/assets/blend_stream.h"
#include "engine/core/asset_id.h"
#include "engine/platform/hdr_image.h"
#include "engine/platform/subprocess.h"

#include <nlohmann/json.hpp>
#include <windows.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cwctype>
#include <fstream>
#include <map>
#include <span>
#include <sstream>
#include <utility>

namespace tajs::assets {
namespace {
namespace fs = std::filesystem;
using Json = nlohmann::json;
using Bytes = std::vector<std::uint8_t>;
constexpr std::size_t maximum_payload = 1ULL << 30;

std::wstring environment(wchar_t const* name) {
    DWORD const count = GetEnvironmentVariableW(name, nullptr, 0);
    if (!count)
        return {};
    std::wstring value(count, L'\0');
    DWORD const  written = GetEnvironmentVariableW(name, value.data(), count);
    if (!written || written >= count)
        throw std::runtime_error("Blender executable configuration changed while reading it.");
    value.resize(written);
    return value;
}
std::string path_text(fs::path const& path) {
    auto const value = path.generic_u8string();
    return {reinterpret_cast<char const*>(value.data()), value.size()};
}
fs::path path(Json const& value) {
    auto const text = value.get<std::string>();
    if (text.find('\0') != std::string::npos)
        throw std::invalid_argument("Blender dependency path contains a NUL character.");
    return fs::path(std::u8string(text.begin(), text.end()));
}
Bytes read(fs::path const& file, std::size_t maximum = maximum_payload) {
    std::ifstream input(file, std::ios::binary | std::ios::ate);
    auto const    size = input.tellg();
    if (size < 0 || static_cast<std::uint64_t>(size) > maximum)
        throw std::runtime_error("Blender source is missing or excessive: " + path_text(file));
    Bytes result(static_cast<std::size_t>(size));
    if (input.seekg(0).fail() || input.read(reinterpret_cast<char*>(result.data()), static_cast<std::streamsize>(result.size())).fail() ||
        input.peek() != std::char_traits<char>::eof() || input.bad())
        throw std::runtime_error("Could not read Blender source: " + path_text(file));
    return result;
}
void write(fs::path const& file, std::span<std::uint8_t const> bytes) {
    fs::create_directories(file.parent_path());
    std::ofstream output(file, std::ios::binary | std::ios::trunc);
    platform::write_blocks(output, bytes);
    output.close();
    if (!output)
        throw std::runtime_error("Could not stage Blender source: " + path_text(file));
}
bool matches(fs::path const& file, std::span<std::uint8_t const> bytes) {
    std::ifstream input(file, std::ios::binary);
    if (!input)
        return false;
    std::array<std::uint8_t, 65536> block{};
    for (std::size_t offset = 0; offset < bytes.size();) {
        auto const count = std::min(block.size(), bytes.size() - offset);
        if (!input.read(reinterpret_cast<char*>(block.data()), static_cast<std::streamsize>(count)) ||
            !std::equal(block.begin(), block.begin() + count, bytes.begin() + offset))
            return false;
        offset += count;
    }
    return input.peek() == std::char_traits<char>::eof() && !input.bad();
}
fs::path snapshot_path(Json const& value) {
    auto const snapshot = path(value);
    if (snapshot.empty() || snapshot.has_root_path() || std::ranges::find(snapshot, fs::path(L"..")) != snapshot.end()) {
        throw std::invalid_argument("Blender snapshot dependency must be a nonempty relative path without parent traversal.");
    }
    auto const normalized = snapshot.lexically_normal();
    if (normalized.filename().empty() || normalized.filename() == L".") {
        throw std::invalid_argument("Blender snapshot dependency must name a file.");
    }
    return normalized;
}
fs::path bridge_script() {
    std::wstring filename(32768, L'\0');
    DWORD const  size = GetModuleFileNameW(nullptr, filename.data(), static_cast<DWORD>(filename.size()));
    if (!size || size >= filename.size())
        throw std::runtime_error("Could not locate the running engine executable.");
    filename.resize(size);
    auto directory = fs::path(filename).parent_path();
    for (unsigned i = 0; i < 4; ++i) {
        auto const script = directory / L"tools" / L"import" / L"blender_bridge.py";
        if (fs::is_regular_file(script))
            return script;
        if (directory == directory.parent_path())
            break;
        directory = directory.parent_path();
    }
    throw std::runtime_error("Blender import bridge is missing. Install tools/import/blender_bridge.py beside the engine executable.");
}
class TemporaryDirectory {
public:
    TemporaryDirectory() {
        auto const name = "tajs-blend-" + asset_id_string(new_asset_id());
        path_ = fs::temp_directory_path() / fs::path(name);
        if (!fs::create_directory(path_))
            throw std::runtime_error("Could not create a private Blender import staging directory.");
    }
    ~TemporaryDirectory() {
        std::error_code error;
        fs::remove_all(path_, error);
    }
    TemporaryDirectory(TemporaryDirectory const&) = delete;
    TemporaryDirectory& operator=(TemporaryDirectory const&) = delete;
    fs::path const& path() const { return path_; }

private:
    fs::path path_;
};
std::vector<unsigned> version(fs::path const& directory) {
    auto const            name = directory.filename().wstring();
    std::vector<unsigned> numbers;
    for (std::size_t i = 0; i < name.size();) {
        if (name[i] < L'0' || name[i] > L'9') {
            ++i;
            continue;
        }
        unsigned value = 0;
        while (i < name.size() && name[i] >= L'0' && name[i] <= L'9') {
            if (value > 100000)
                break;
            value = value * 10 + static_cast<unsigned>(name[i++] - L'0');
        }
        numbers.push_back(value);
    }
    return numbers;
}
fs::path manifest_path(fs::path source) {
    source += L".tajs-source.json";
    return source;
}
} // namespace

fs::path find_blender_executable() {
    if (auto const configured = environment(L"TAJS_BLENDER_EXECUTABLE"); !configured.empty()) {
        auto const candidate = fs::absolute(configured);
        if (!fs::is_regular_file(candidate))
            throw std::runtime_error("TAJS_BLENDER_EXECUTABLE does not name an installed Blender executable.");
        return candidate;
    }
    std::vector<fs::path> candidates;
    for (auto const* variable : {L"ProgramW6432", L"ProgramFiles"}) {
        auto const root = environment(variable);
        if (root.empty())
            continue;
        auto const foundation = fs::path(root) / L"Blender Foundation";
        if (!fs::is_directory(foundation))
            continue;
        for (auto const& entry : fs::directory_iterator(foundation)) {
            auto const executable = entry.path() / L"blender.exe";
            if (entry.is_directory() && fs::is_regular_file(executable))
                candidates.push_back(executable);
        }
    }
    if (!candidates.empty()) {
        std::ranges::sort(candidates, [](auto const& a, auto const& b) { return version(a.parent_path()) > version(b.parent_path()); });
        return candidates.front();
    }
    std::wstring located(32768, L'\0');
    DWORD const  count = SearchPathW(nullptr, L"blender.exe", nullptr, static_cast<DWORD>(located.size()), located.data(), nullptr);
    if (count && count < located.size()) {
        located.resize(count);
        return fs::absolute(located);
    }
    throw std::runtime_error(
        "Importing .blend sources requires an installed Blender with Python and NumPy. Install Blender or set TAJS_BLENDER_EXECUTABLE to blender.exe. Saved native assets do not require Blender.");
}

ModelSource load_blend(fs::path const& input, ModelSourceFile const& observe, bool, ModelImportOptions options,
                       BlendSourceDependency const& dependency, BlendManifest const& generated) {
    TAJS_PROFILE_SCOPE_CATEGORY("Asset.Import.Blender", tajs::diagnostics::Category::Asset);
    auto const                 source = fs::weakly_canonical(fs::absolute(input));
    platform::MappedFile const document(source);
    auto const                 original = document.bytes();
    if (original.size() < 12)
        throw std::invalid_argument("Blender source is too short to contain a .blend document.");
    TemporaryDirectory           temporary;
    auto const                   output = temporary.path() / L"scene.tajsblend", report_path = temporary.path() / L"report.json";
    auto const                   manifest = manifest_path(source);
    fs::path                     evaluation_source = source, evaluation_manifest = manifest;
    Bytes                        manifest_bytes;
    std::map<fs::path, fs::path> staged_dependencies;
    if (fs::is_regular_file(manifest)) {
        manifest_bytes = read(manifest, 16ULL * 1024 * 1024);
        auto const metadata = Json::parse(manifest_bytes);
        if (!metadata.is_object() || metadata.value("format", "") != "tajs.blend.source" || metadata.value("version", 0) != 1 ||
            !metadata.contains("dependencies") || !metadata.at("dependencies").is_array() || !metadata.contains("original_source") ||
            !metadata.at("original_source").is_string() || !path(metadata.at("original_source")).is_absolute()) {
            throw std::invalid_argument("Unsupported managed Blender source manifest.");
        }
        // Blender's main-file loader can remove the extended Windows path
        // prefix even when Python can read it. Stage only the declared closure
        // in our private short directory; persistent provenance stays original.
        evaluation_source = temporary.path() / L"source" / L"source.blend";
        evaluation_manifest = manifest_path(evaluation_source);
        for (auto const& entry : metadata.at("dependencies")) {
            auto const snapshot = snapshot_path(entry.at("snapshot"));
            if (snapshot == evaluation_source.filename() || snapshot == evaluation_manifest.filename()) {
                throw std::invalid_argument("Blender snapshot dependency collides with its staged main file or manifest.");
            }
            staged_dependencies.emplace(snapshot, source.parent_path() / snapshot);
        }
        for (auto const& [snapshot, original_path] : staged_dependencies) {
            platform::MappedFile const file(original_path);
            auto const                 bytes = file.bytes();
            write(evaluation_source.parent_path() / snapshot, bytes);
        }
        write(evaluation_source, original);
        write(evaluation_manifest, manifest_bytes);
    }
    auto const                executable = find_blender_executable();
    auto const                script = bridge_script();
    std::vector<std::wstring> arguments{L"--background",
                                        L"--factory-startup",
                                        L"--disable-autoexec",
                                        L"--python-exit-code",
                                        L"13",
                                        L"--python",
                                        script.native(),
                                        L"--",
                                        L"--source",
                                        evaluation_source.native(),
                                        L"--output",
                                        output.native(),
                                        L"--report",
                                        report_path.native()};
    if (!manifest_bytes.empty()) {
        arguments.push_back(L"--manifest");
        arguments.push_back(evaluation_manifest.native());
    }
    if (options.allow_missing_textures)
        arguments.push_back(L"--allow-missing-textures");
    auto const process = platform::run_process(executable, arguments, temporary.path(), std::chrono::hours(2), std::chrono::minutes(5));
    if (process.timed_out)
        throw std::runtime_error("Blender import timed out (five minutes without output or two hours overall). Last activity: " +
                                 process.output.substr(process.output.size() > 800 ? process.output.size() - 800 : 0));
    Json report;
    if (fs::is_regular_file(report_path)) {
        auto const data = read(report_path, 16ULL * 1024 * 1024);
        report = Json::parse(data);
    }
    if (!report.is_object() || report.value("version", 0) != 1) {
        auto const tail = process.output.substr(process.output.size() > 3000 ? process.output.size() - 3000 : 0);
        throw std::runtime_error("Blender import bridge did not return a valid report (exit " + std::to_string(process.exit_code) + "). " +
                                 tail);
    }
    if (!options.allow_missing_textures && report.contains("missing_images") && !report.at("missing_images").empty()) {
        std::string missing = "Blender image dependencies are missing:";
        for (auto const& item : report.at("missing_images"))
            missing += "\n" + item.get<std::string>();
        throw MissingTextureDependency(missing);
    }
    if (process.exit_code != 0 || !report.value("success", false)) {
        auto const summary = report.value("error", "Blender evaluation failed");
        auto const trace = report.value("traceback", "");
        throw std::runtime_error("Blender import failed: " + summary + (trace.empty() ? "" : "\n" + trace));
    }
    if (!manifest_bytes.empty()) {
        if (!matches(manifest, manifest_bytes))
            throw std::runtime_error("Managed Blender source manifest changed during scene evaluation; retry the import.");
        for (auto const& [snapshot, original_path] : staged_dependencies) {
            platform::MappedFile const staged(evaluation_source.parent_path() / snapshot);
            if (!matches(original_path, staged.bytes())) {
                throw std::runtime_error("Managed Blender dependency changed during scene evaluation; retry the import: " +
                                         path_text(original_path));
            }
        }
    }
    auto result = load_blend_stream(output, options);
    if (report.contains("missing_images")) {
        for (auto const& missing : report.at("missing_images")) {
            result.missing_images.push_back(path(missing));
        }
    }
    for (auto const& message : report.at("diagnostics"))
        result.diagnostics.push_back(message.get<std::string>());
    if (observe)
        observe(source.filename(), original);
    std::map<fs::path, fs::path> targets;
    for (auto const& entry : report.at("dependencies")) {
        auto const snapshot = snapshot_path(entry.at("snapshot"));
        auto       actual = path(entry.at("source"));
        if (!actual.is_absolute()) {
            throw std::invalid_argument("Blender import report contains an invalid source dependency locator.");
        }
        if (auto const staged = staged_dependencies.find(snapshot); staged != staged_dependencies.end()) {
            if (!fs::equivalent(actual, evaluation_source.parent_path() / snapshot)) {
                throw std::invalid_argument("Blender dependency report differs from its declared staged snapshot.");
            }
            actual = staged->second;
        } else {
            auto const relative = fs::weakly_canonical(actual).lexically_relative(temporary.path());
            if (!relative.empty() && *relative.begin() != L"..") {
                throw std::invalid_argument("Blender dependency report contains an undeclared temporary source path.");
            }
        }
        auto const [found, inserted] = targets.emplace(snapshot, actual);
        if (!inserted) {
            if (found->second != actual)
                throw std::invalid_argument("Blender dependencies collide in the managed source snapshot.");
            continue;
        }
        platform::MappedFile const file(actual);
        auto const                 bytes = file.bytes();
        if (staged_dependencies.contains(snapshot) && !matches(evaluation_source.parent_path() / snapshot, bytes)) {
            throw std::runtime_error("Managed Blender dependency changed while the evaluated scene was importing; retry the import: " +
                                     path_text(actual));
        }
        if (dependency)
            dependency(snapshot, actual, bytes);
        else if (observe)
            observe(snapshot, bytes);
    }
    auto const encoded_manifest = report.at("manifest").dump(2) + "\n";
    auto const generated_manifest =
        std::span<std::uint8_t const>(reinterpret_cast<std::uint8_t const*>(encoded_manifest.data()), encoded_manifest.size());
    if (generated)
        generated(manifest.filename(), generated_manifest, manifest_bytes);
    if (report.contains("environment")) {
        auto const& entry = report.at("environment");
        auto const  filename = path(entry.at("file"));
        if (filename != filename.filename())
            throw std::invalid_argument("Blender environment output must be inside its staging directory.");
        auto data = read(temporary.path() / filename);
        static_cast<void>(platform::decode_radiance_hdr(data));
        auto const             values = entry.at("transform").get<std::array<float, 16>>();
        ModelEnvironmentSource environment{.name = entry.at("name").get<std::string>(),
                                           .key = "world",
                                           .image = std::make_shared<ImageAsset const>(ImageAsset{std::move(data)}),
                                           .strength = entry.at("strength").get<float>()};
        for (unsigned row = 0; row < 4; ++row)
            for (unsigned col = 0; col < 4; ++col)
                environment.transform.m[row][col] = values[row * 4 + col];
        auto const index = result.environments.size();
        result.environments.push_back(std::move(environment));
        result.nodes.push_back({.name = "Blender World",
                                .parent = {},
                                .mesh = {},
                                .transform = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1},
                                .environment = index});
    }
    // The document handle denies writes and replacement throughout evaluation.
    if (!manifest_bytes.empty() && !matches(manifest, manifest_bytes)) {
        throw std::runtime_error("Managed Blender source manifest changed while the evaluated scene was importing; retry the import.");
    }
    return result;
}
} // namespace tajs::assets
