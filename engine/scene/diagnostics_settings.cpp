#include "engine/scene/diagnostics_settings.h"

#include "engine/core/document_json.h"

#include <algorithm>
#include <array>
#include <format>
#include <type_traits>

namespace tajs::scene {
namespace {
using Settings = DiagnosticsSettings;
using Group = DiagnosticsSettingGroup;
using Constraint = decltype(core::SettingDefinition::constraint);
using namespace document_json;

template <auto Member>
DiagnosticsSettingDefinition field(std::string_view key, std::string_view label, std::string_view description, Group group,
                                   std::string_view unit = {}, Constraint constraint = {}, bool restart = false) {
    using Value = std::remove_cvref_t<decltype(std::declval<Settings>().*Member)>;
    auto const get = [](Settings const& settings) -> core::SettingValue { return settings.*Member; };
    auto const set = [](Settings& settings, core::SettingValue const& value) { settings.*Member = std::get<Value>(value); };
    return {{key, label, description, static_cast<unsigned>(core::SettingScope::Project), get(Settings{}), unit, constraint, restart},
            group,
            get,
            set};
}

std::array const schema{
    field<&Settings::enabled>("enabled", "Collection", "Enables the bounded native diagnostics recorder.", Group::Collection),
    field<&Settings::cpu_scopes>("cpu_scopes", "Coarse CPU scopes", "Records elapsed phases, including time spent waiting or descheduled.",
                                 Group::Collection),
    field<&Settings::sparse_events>("sparse_events", "Lifecycle events", "Records transitions, jobs and diagnostic messages.",
                                    Group::Collection),
    field<&Settings::tracy_cpu>("tracy_cpu", "Tracy CPU tracing",
                                "Enables detailed CPU zones when the optional Tracy backend is built and connected.", Group::Collection),
    field<&Settings::observer_cost>("observer_cost", "Recorder overhead", "Measures the time spent publishing native diagnostic records.",
                                    Group::Collection),
    field<&Settings::gpu_timestamps>("gpu_timestamps", "GPU stage queries", "Collects asynchronous completed GPU stage intervals.",
                                     Group::Collection),
    field<&Settings::detailed_gpu>("detailed_gpu", "Detailed GPU timings",
                                   "Times nested operations with GPU stage queries enabled. Extra timestamps affect performance.",
                                   Group::Collection),
    field<&Settings::gpu_markers>("gpu_markers", "GPU markers", "Emits named command-list regions when the marker backend is available.",
                                  Group::Collection),
    field<&Settings::resource_events>("resource_events", "GPU resource events",
                                      "Tracks engine-visible resource lifetimes and logical sizes, not physical residency.",
                                      Group::Collection),
    field<&Settings::submission_counters>(
        "submission_counters", "GPU draw counts",
        "Collects draw counts, submitted primitives, vertex invocations and clipping per depth and shadow view. Adds GPU queries and copies.",
        Group::Collection),
    field<&Settings::ray_counters>("ray_counters", "Instrumented rays",
                                   "Requests an instrumented shader variant. Its results are not an ordinary performance baseline.",
                                   Group::Collection),
    field<&Settings::event_capacity>("event_capacity", "Recent events", "Maximum events retained in the native history ring.",
                                     Group::History, "records", core::SettingRange{16, 262144}),
    field<&Settings::frame_capacity>("frame_capacity", "Recent frames", "Maximum frame summaries retained in the native history ring.",
                                     Group::History, "records", core::SettingRange{16, 65536}),
    field<&Settings::capture_event_limit>("capture_event_limit", "Capture events",
                                          "Hard record limit for a session; truncation is reported.", Group::History, "records",
                                          core::SettingRange{16, 1048576}),
    field<&Settings::capture_frame_limit>("capture_frame_limit", "Capture frames",
                                          "Hard frame limit for a session; truncation is reported.", Group::History, "records",
                                          core::SettingRange{16, 262144}),
    field<&Settings::pre_trigger_ms>("pre_trigger_ms", "Before trigger",
                                     "Retains available native history before a spike or manual trigger.", Group::History, "ms",
                                     core::SettingRange{0, 600000}),
    field<&Settings::post_trigger_ms>("post_trigger_ms", "After trigger", "Continues recording after a trigger.", Group::History, "ms",
                                      core::SettingRange{1, 600000}),
    field<&Settings::spike_threshold_ms>(
        "spike_threshold_ms", "Spike threshold",
        "Triggers on a completed scene GPU interval or editor update exceeding this value; does not diagnose a cause.", Group::History,
        "ms", core::SettingRange{0.1F, 60000}),
    field<&Settings::telemetry_interval_ms>(
        "telemetry_interval_ms", "Sample interval",
        "Requested process and device sampling interval; a provider may use a coarser supported interval.", Group::Telemetry, "ms",
        core::SettingRange{100, 60000}),
    field<&Settings::telemetry_stale_ms>("telemetry_stale_ms", "Stale after",
                                         "Marks a sample stale after this age; stale samples are not replaced with zero.", Group::Telemetry,
                                         "ms", core::SettingRange{100, 600000}),
    field<&Settings::process_memory>("process_memory", "Process memory",
                                     "Samples private commit and resident working set, including third-party allocations.",
                                     Group::Telemetry),
    field<&Settings::system_load>("system_load", "System load",
                                  "Samples whole-system CPU and selected-adapter utilization; these are not engine-only counters.",
                                  Group::Telemetry),
    field<&Settings::gpu_memory>("gpu_memory", "GPU budget and usage", "Samples DXGI process memory and engine GPU allocation totals.",
                                 Group::Telemetry),
    field<&Settings::adlx_telemetry>(
        "adlx_telemetry", "AMD ADLX sensors",
        "Starts read-only AMD sensor sampling when ADLX is available. It does not change clock or power policy.", Group::Telemetry),
    field<&Settings::gpu_utilization>("gpu_utilization", "GPU utilization", "Requests supported ADLX utilization sensors.",
                                      Group::Telemetry),
    field<&Settings::gpu_clocks>("gpu_clocks", "GPU clocks", "Requests supported ADLX GPU and memory clock sensors.", Group::Telemetry),
    field<&Settings::gpu_temperature>("gpu_temperature", "GPU temperature", "Requests supported ADLX temperature sensors.",
                                      Group::Telemetry),
    field<&Settings::gpu_power>("gpu_power", "GPU power", "Requests supported ADLX board power sensors.", Group::Telemetry),
    field<&Settings::api_validation>("api_validation", "D3D12 debug layer",
                                     "Requested device-creation validation policy. Effective startup configuration is reported separately.",
                                     Group::Validation, {}, {}, true),
    field<&Settings::gpu_validation>("gpu_validation", "GPU validation",
                                     "Requested GPU-based validation; changes require device recreation and perturb performance.",
                                     Group::Validation, {}, {}, true),
    field<&Settings::dred_breadcrumbs>("dred_breadcrumbs", "DRED breadcrumbs", "Requested automatic device-removal breadcrumbs.",
                                       Group::Validation, {}, {}, true),
    field<&Settings::dred_page_faults>("dred_page_faults", "DRED page faults", "Requested device-removal page-fault tracking.",
                                       Group::Validation, {}, {}, true),
    field<&Settings::dred_contexts>("dred_contexts", "DRED contexts", "Requested named breadcrumb contexts.", Group::Validation, {}, {},
                                    true),
    field<&Settings::external_tools>(
        "external_tools", "External tool integration",
        "Allows explicit user capture/export actions to open configured external tools; tools are never launched implicitly.",
        Group::Tools),
    field<&Settings::show_hud>("show_hud", "Viewport diagnostics HUD", "Shows scene FPS, frame time and completed GPU stage timings.",
                               Group::Display),
    field<&Settings::graph_window_ms>("graph_window_ms", "Graph window",
                                      "Visible timeline window; collection continues while the analysis view is frozen.", Group::Display,
                                      "ms", core::SettingRange{100, 600000}),
    field<&Settings::cpu_budget_ms>("cpu_budget_ms", "CPU update budget",
                                    "Annotates measurements without changing rendering quality or pacing.", Group::Display, "ms",
                                    core::SettingRange{0.1F, 60000}),
    field<&Settings::gpu_budget_ms>("gpu_budget_ms", "Scene GPU budget",
                                    "Annotates the scene GPU stage sum, not complete displayed-frame latency.", Group::Display, "ms",
                                    core::SettingRange{0.1F, 60000}),
};
} // namespace

std::span<DiagnosticsSettingDefinition const> diagnostics_setting_schema() { return schema; }
core::SettingValue diagnostics_setting_value(DiagnosticsSettings const& settings, std::size_t index) {
    return schema.at(index).get(settings);
}
bool diagnostics_setting_is_default(DiagnosticsSettings const& settings, std::size_t index) {
    auto const& definition = schema.at(index);
    return definition.get(settings) == definition.default_value;
}
void validate_diagnostics_settings(DiagnosticsSettings const& settings) {
    for (auto const& definition : schema) {
        core::validate_setting_value(definition, definition.get(settings));
    }
}
bool edit_diagnostics_setting(DiagnosticsSettings& settings, std::string_view key, std::optional<std::string_view> value) {
    auto const definition = std::ranges::find(schema, key, &DiagnosticsSettingDefinition::key);
    if (definition == schema.end()) {
        throw std::invalid_argument(std::format("Unknown diagnostics setting '{}'.", key));
    }
    auto const next = value ? core::parse_setting_value(*definition, *value) : definition->default_value;
    if (next == definition->get(settings)) {
        return false;
    }
    definition->set(settings, next);
    return true;
}
std::string encode_diagnostics_settings(DiagnosticsSettings const& settings) {
    validate_diagnostics_settings(settings);
    auto value = Json::object();
    for (auto const& definition : schema) {
        std::visit(
            [&]<class T>(T const& scalar) {
                if constexpr (std::is_same_v<T, bool> || std::is_same_v<T, unsigned> || std::is_same_v<T, float>) {
                    value[definition.key] = scalar;
                } else {
                    throw std::logic_error("Unsupported diagnostics setting storage type.");
                }
            },
            definition.get(settings));
    }
    return value.dump();
}
DiagnosticsSettings decode_diagnostics_settings(std::string_view source) {
    auto const value = parse_json(source);
    require_object(value);
    DiagnosticsSettings settings;
    for (auto item = value.begin(); item != value.end(); ++item) {
        auto const definition = std::ranges::find(schema, item.key(), &DiagnosticsSettingDefinition::key);
        if (definition == schema.end()) {
            throw std::invalid_argument("Unknown diagnostics setting '" + item.key() + "'.");
        }
        auto const scalar = std::visit(
            [&]<class T>(T const&) -> core::SettingValue {
                if constexpr (std::is_same_v<T, bool>) {
                    if (!item->is_boolean()) {
                        throw std::invalid_argument("Expected a boolean diagnostics setting.");
                    }
                    return item->get<bool>();
                } else if constexpr (std::is_same_v<T, unsigned>) {
                    return read_unsigned<unsigned>(*item);
                } else if constexpr (std::is_same_v<T, float>) {
                    return read_number(*item);
                } else {
                    throw std::logic_error("Unsupported diagnostics setting storage type.");
                }
            },
            definition->default_value);
        core::validate_setting_value(*definition, scalar);
        definition->set(settings, scalar);
    }
    validate_diagnostics_settings(settings);
    return settings;
}
} // namespace tajs::scene
