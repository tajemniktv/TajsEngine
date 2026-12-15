#pragma once

#include "engine/core/settings.h"

namespace tajs::scene {
// Collection policy is project data. Machine tool paths and the inspected session
// belong to editor preferences; no field here changes the rendered image.
struct DiagnosticsSettings {
    bool     enabled = true;
    bool     cpu_scopes = true;
    bool     sparse_events = true;
    bool     tracy_cpu = true;
    bool     observer_cost = true;
    bool     gpu_timestamps = true;
    bool     gpu_markers = true;
    bool     resource_events = true;
    bool     ray_counters = false;
    bool     submission_counters = false;
    bool     detailed_gpu = false;
    unsigned event_capacity = 8192;
    unsigned frame_capacity = 2048;
    unsigned capture_event_limit = 262144;
    unsigned capture_frame_limit = 65536;
    unsigned pre_trigger_ms = 5000;
    unsigned post_trigger_ms = 2000;
    float    spike_threshold_ms = 50;
    unsigned telemetry_interval_ms = 1000;
    unsigned telemetry_stale_ms = 5000;
    bool     process_memory = true;
    bool     system_load = true;
    bool     gpu_memory = true;
    bool     adlx_telemetry = false;
    bool     gpu_utilization = true;
    bool     gpu_clocks = true;
    bool     gpu_temperature = true;
    bool     gpu_power = true;
    bool     api_validation = false;
    bool     gpu_validation = false;
    bool     dred_breadcrumbs = false;
    bool     dred_page_faults = false;
    bool     dred_contexts = false;
    bool     external_tools = true;
    bool     show_hud = true;
    unsigned graph_window_ms = 10000;
    float    cpu_budget_ms = 16.6667F;
    float    gpu_budget_ms = 16.6667F;

    bool operator==(DiagnosticsSettings const&) const = default;
};

enum class DiagnosticsSettingGroup { Collection, History, Telemetry, Validation, Tools, Display };

struct DiagnosticsSettingDefinition : core::SettingDefinition {
    DiagnosticsSettingGroup group{};
    core::SettingValue (*get)(DiagnosticsSettings const& settings);
    void (*set)(DiagnosticsSettings& settings, core::SettingValue const& value);
};

std::span<DiagnosticsSettingDefinition const> diagnostics_setting_schema();
core::SettingValue diagnostics_setting_value(DiagnosticsSettings const& settings, std::size_t index);
bool diagnostics_setting_is_default(DiagnosticsSettings const& settings, std::size_t index);
void validate_diagnostics_settings(DiagnosticsSettings const& settings);
bool edit_diagnostics_setting(DiagnosticsSettings& settings, std::string_view key, std::optional<std::string_view> value);
std::string encode_diagnostics_settings(DiagnosticsSettings const& settings);
DiagnosticsSettings decode_diagnostics_settings(std::string_view source);
} // namespace tajs::scene
