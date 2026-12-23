#include "editor/diagnostics/shader_stats.h"

#include "engine/core/document_json.h"
#include "engine/platform/diagnostics/artifact_identity.h"

#include <windows.h>
#include <array>
#include <format>
#include <fstream>
#include <stdexcept>

namespace tajs::editor {
namespace {
using document_json::Json;

ShaderStatRows read_stats(Json const& value) {
    auto       number = [&](char const* key) { return document_json::read_unsigned<unsigned>(value.at(key)); };
    auto const vgpr = number("vgpr"), sgpr = number("sgpr"), wave = number("wave");
    auto const limit = number("vgpr_wave_ceiling");
    if (!vgpr || vgpr > 256 || !sgpr || sgpr > 128 || (wave != 32 && wave != 64) || !limit || limit > 20 || !number("isa_bytes"))
        throw std::invalid_argument("Invalid Navi 10 shader statistics");
    auto const  scratch = value.at("scratch_enabled").get<bool>();
    auto const& compiler = value.at("rga_sha256").get_ref<std::string const&>();
    if (compiler.size() != 64 || compiler.find_first_not_of("0123456789abcdef") != std::string::npos)
        throw std::invalid_argument("Invalid RGA identity");
    auto const     bytes = value.find("scratch_bytes");
    auto const     scratch_label = scratch && bytes != value.end() && !bytes->is_null() ? std::format(L"{} B", number("scratch_bytes"))
                                   : scratch                                            ? L"on"
                                                                                        : L"off";
    ShaderStatRows rows{
        {L"Offline shader ISA",
         std::format(L"gfx1010 · wave{} · {} B · RGA {}", wave, number("isa_bytes"), std::wstring(compiler.begin(), compiler.begin() + 8))},
        {L"Registers", std::format(L"{} VGPR · {} SGPR", vgpr, sgpr)},
        {L"VGPR ceiling", std::format(L"≤ {} waves/SIMD · theoretical", limit)},
        {L"Spills", std::format(L"{} vector · {} scalar · scratch {}", number("vgpr_spills"), number("sgpr_spills"), scratch_label)}};
    if (value.contains("scalar_loads") && value.contains("vector_loads"))
        rows.emplace_back(L"Static ISA", std::format(L"{} instructions · {} scalar / {} vector buffer loads", number("static_instructions"),
                                                     number("scalar_loads"), number("vector_loads")));
    return rows;
}
} // namespace

ShaderStatsCache load_shader_stats(std::filesystem::path const& shaders, std::string_view adapter, std::filesystem::path cache) {
    // Restrict these static estimates to Navi 10. The adapter string includes
    // the DXGI vendor and PCI ID, independent of the localized product name.
    if (!adapter.contains(";vendor=1002;device=731f;"))
        return {.unavailable = L"Offline analysis requires a supported Navi 10 adapter", .variants = {}};
    try {
        if (cache.empty()) {
            std::wstring root(32768, L'\0');
            auto const   count = GetEnvironmentVariableW(L"LOCALAPPDATA", root.data(), static_cast<DWORD>(root.size()));
            if (!count || count >= root.size())
                return {.unavailable = L"Local profile directory unavailable", .variants = {}};
            root.resize(count);
            cache = std::filesystem::path(root) / L"TajemnikTV/TajsEngine/Profiles/lighting-gfx1010.json";
        }
        std::ifstream input(cache, std::ios::binary);
        if (!input)
            return {.unavailable = L"Run lighting_isa.py --publish-editor and restart", .variants = {}};
        if (std::filesystem::file_size(cache) > 65536)
            return {.unavailable = L"Invalid shader statistics file", .variants = {}};
        auto const report = Json::parse(input);
        if (report.at("schema") != 2 || report.at("target") != "gfx1010")
            return {.unavailable = L"Unsupported shader statistics format or target", .variants = {}};
        auto const& entries = report.at("shaders");
        document_json::require_object(entries);
        ShaderStatsCache result;
        // Never open paths supplied by the report. Resolve only known pipeline
        // layouts with the exact staged VS and PS bytes used by this build.
        constexpr std::array stems{"Shade-no-local-rays",
                                   "ShadeVisibility-no-local-rays",
                                   "ShadeVisibilityCompact",
                                   "ResolveOpaqueMaterial",
                                   "ShadeResolvedMaterial",
                                   "AmbientOcclusion",
                                   "ScreenReflections",
                                   "RayAmbientOcclusion",
                                   "RayAmbientOcclusion-compressed8",
                                   "RayTracedReflections",
                                   "RayTracedReflections-compressed8",
                                   "VisibilityLocalShadowMask",
                                   "VisibilityLocalShadowMask-compressed8",
                                   "TraceReferenceOpaque-compressed8-no-mesh-proposals",
                                   "PathGenerate-compressed8",
                                   "PathAdvance-compressed8",
                                   "PathTraverse-compressed8",
                                   "PathShade-compressed8",
                                   "PathShadow-compressed8",
                                   "PathMeshLight-compressed8",
                                   "PathContinue-compressed8",
                                   "PathAccumulate-compressed8",
                                   "TraceReference",
                                   "TraceReference-compressed8",
                                   "TraceReferenceOpaque",
                                   "TraceReferenceOpaque-compressed8",
                                   "TraceReferenceThin",
                                   "TraceReferenceThin-compressed8",
                                   "TraceReferenceAllHits",
                                   "TraceReferenceAllHits-compressed8"};
        for (std::string_view stem : stems) {
            auto const name = std::format("{}.dxil", stem);
            if (!entries.contains(name))
                continue;
            auto const& entry = entries.at(name);
            auto const  vertex = stem == "Shade-no-local-rays" ? "ViewVertex.dxil" : "PreviewVertex.dxil";
            using platform::diagnostics::file_sha256;
            auto const vertex_hash =
                (stem.starts_with("TraceReference") || stem.starts_with("Path")) ? std::string{} : file_sha256(shaders / vertex);
            if (entry.at("shader_sha256") != file_sha256(shaders / name) || entry.at("vertex_sha256") != vertex_hash)
                result.variants[name] = {{L"Offline shader ISA", L"Stale DXIL · regenerate shader statistics"}};
            else
                result.variants[name] = read_stats(entry);
        }
        return result;
    } catch (std::exception const&) {
        return {.unavailable = L"Shader statistics or staged DXIL unreadable", .variants = {}};
    }
}

ShaderStatRows shader_stat_rows(ShaderStatsCache const& cache, renderer::CompletedRenderFrame const& frame, renderer::Stage stage) {
    using renderer::Stage;
    auto const variant = frame.stage_shader(stage);
    if (variant.empty())
        return {};
    ShaderStatRows rows;
    if (!cache.unavailable.empty())
        rows.emplace_back(L"Offline shader ISA", cache.unavailable);
    else if (auto const entry = cache.variants.find(variant); entry != cache.variants.end())
        rows = entry->second;
    else
        rows.emplace_back(L"Offline shader ISA", L"No matching shader analysis");
    if (stage == Stage::Reference) {
        for (auto const& kernel : frame.path_kernels) {
            rows.emplace_back(L"Path kernel", std::wstring(kernel.begin(), kernel.end()));
            if (auto const found = cache.variants.find(kernel); found != cache.variants.end())
                rows.insert(rows.end(), found->second.begin(), found->second.end());
        }
    }
    return rows;
}
} // namespace tajs::editor
