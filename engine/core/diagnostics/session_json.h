#pragma once

// Private session codec. Kept independent of engine document codecs so the
// headless profiler/tests can build without platform or rendering dependencies.
#include "engine/core/diagnostics/session.h"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <initializer_list>
#include <limits>
#include <stdexcept>

namespace tajs::diagnostics::session_json {
using Json = nlohmann::ordered_json;
inline void fields(Json const& value, std::initializer_list<std::string_view> names,
                   std::initializer_list<std::string_view> optional = {}) {
    auto const present_optional = std::count_if(optional.begin(), optional.end(), [&](auto name) { return value.contains(name); });
    if (!value.is_object() || value.size() != names.size() + static_cast<std::size_t>(present_optional)) {
        throw std::invalid_argument("Invalid session object field count.");
    }
    for (auto const& [key, item] : value.items()) {
        static_cast<void>(item);
        if (std::find(names.begin(), names.end(), key) == names.end() &&
            std::find(optional.begin(), optional.end(), key) == optional.end()) {
            throw std::invalid_argument("Unknown session field: " + key);
        }
    }
}
template <typename T = std::uint64_t> inline T unsigned_number(Json const& value) {
    if (!value.is_number_unsigned()) {
        throw std::invalid_argument("Expected unsigned session integer.");
    }
    auto const number = value.get<std::uint64_t>();
    if (number > std::numeric_limits<T>::max()) {
        throw std::invalid_argument("Session integer is out of range.");
    }
    return static_cast<T>(number);
}
inline double number(Json const& value) {
    if (!value.is_number()) {
        throw std::invalid_argument("Expected numeric session value.");
    }
    auto const result = value.get<double>();
    if (!std::isfinite(result)) {
        throw std::invalid_argument("Session numbers must be finite.");
    }
    return result;
}
inline std::string string(Json const& value, std::size_t limit = 16384) {
    if (!value.is_string() || value.get_ref<std::string const&>().size() > limit) {
        throw std::invalid_argument("Invalid session string.");
    }
    auto result = value.get<std::string>();
    if (result.find('\0') != std::string::npos) {
        throw std::invalid_argument("Session strings cannot contain NUL.");
    }
    return result;
}
template <std::size_t Size> inline void fixed_text(Json const& value, std::array<char, Size>& destination) {
    auto const text = string(value, Size - 1);
    std::copy(text.begin(), text.end(), destination.begin());
}
template <typename Enum> inline Enum enumeration(Json const& value, std::uint8_t maximum) {
    auto const result = unsigned_number<std::uint8_t>(value);
    if (result > maximum) {
        throw std::invalid_argument("Unknown session enumeration value.");
    }
    return static_cast<Enum>(result);
}
inline Json encode(Settings const& value) {
    return {{"enabled", value.enabled},
            {"cpu_scopes", value.cpu_scopes},
            {"sparse_events", value.sparse_events},
            {"tracy_cpu", value.tracy_cpu},
            {"measure_observer_cost", value.measure_observer_cost},
            {"event_capacity", value.event_capacity},
            {"frame_capacity", value.frame_capacity},
            {"capture_event_limit", value.capture_event_limit},
            {"capture_frame_limit", value.capture_frame_limit},
            {"pre_trigger_ms", value.pre_trigger_ms},
            {"post_trigger_ms", value.post_trigger_ms},
            {"spike_threshold_ms", value.spike_threshold_ms}};
}
inline Settings decode_settings(Json const& value) {
    fields(value, {"enabled", "cpu_scopes", "sparse_events", "tracy_cpu", "measure_observer_cost", "event_capacity", "frame_capacity",
                   "capture_event_limit", "capture_frame_limit", "pre_trigger_ms", "post_trigger_ms", "spike_threshold_ms"});
    Settings result;
    result.enabled = value.at("enabled").get<bool>();
    result.cpu_scopes = value.at("cpu_scopes").get<bool>();
    result.sparse_events = value.at("sparse_events").get<bool>();
    result.tracy_cpu = value.at("tracy_cpu").get<bool>();
    result.measure_observer_cost = value.at("measure_observer_cost").get<bool>();
    result.event_capacity = unsigned_number<std::uint32_t>(value.at("event_capacity"));
    result.frame_capacity = unsigned_number<std::uint32_t>(value.at("frame_capacity"));
    result.capture_event_limit = unsigned_number<std::uint32_t>(value.at("capture_event_limit"));
    result.capture_frame_limit = unsigned_number<std::uint32_t>(value.at("capture_frame_limit"));
    result.pre_trigger_ms = unsigned_number<std::uint32_t>(value.at("pre_trigger_ms"));
    result.post_trigger_ms = unsigned_number<std::uint32_t>(value.at("post_trigger_ms"));
    result.spike_threshold_ms = number(value.at("spike_threshold_ms"));
    validate_settings(result);
    return result;
}
inline Json encode(Statistics const& value) {
    return {{"events_published", value.events_published},
            {"frames_published", value.frames_published},
            {"events_overwritten", value.events_overwritten},
            {"frames_overwritten", value.frames_overwritten},
            {"contention_drops", value.contention_drops},
            {"text_truncations", value.text_truncations},
            {"observer_calls", value.observer_calls},
            {"observer_ticks", value.observer_ticks},
            {"observer_max_ticks", value.observer_max_ticks},
            {"configuration_generation", value.configuration_generation},
            {"event_contention_drops", value.event_contention_drops},
            {"frame_contention_drops", value.frame_contention_drops},
            {"event_queue_overflows", value.event_queue_overflows},
            {"frame_queue_overflows", value.frame_queue_overflows},
            {"event_staging_capacity", value.event_staging_capacity},
            {"frame_staging_capacity", value.frame_staging_capacity},
            {"events_collected", value.events_collected},
            {"frames_collected", value.frames_collected},
            {"collector_calls", value.collector_calls},
            {"collector_ticks", value.collector_ticks},
            {"collector_max_ticks", value.collector_max_ticks},
            {"background_collection", value.background_collection},
            {"collector_interval_ms", value.collector_interval_ms}};
}
inline Statistics decode_statistics(Json const& value) {
    fields(value, {"events_published",      "frames_published",         "events_overwritten",     "frames_overwritten",
                   "contention_drops",      "text_truncations",         "observer_calls",         "observer_ticks",
                   "observer_max_ticks",    "configuration_generation", "event_contention_drops", "frame_contention_drops",
                   "event_queue_overflows", "frame_queue_overflows",    "event_staging_capacity", "frame_staging_capacity",
                   "events_collected",      "frames_collected",         "collector_calls",        "collector_ticks",
                   "collector_max_ticks",   "background_collection",    "collector_interval_ms"});
    return {unsigned_number(value.at("events_published")),
            unsigned_number(value.at("frames_published")),
            unsigned_number(value.at("events_overwritten")),
            unsigned_number(value.at("frames_overwritten")),
            unsigned_number(value.at("contention_drops")),
            unsigned_number(value.at("text_truncations")),
            unsigned_number(value.at("observer_calls")),
            unsigned_number(value.at("observer_ticks")),
            unsigned_number(value.at("observer_max_ticks")),
            unsigned_number(value.at("configuration_generation")),
            unsigned_number(value.at("event_contention_drops")),
            unsigned_number(value.at("frame_contention_drops")),
            unsigned_number(value.at("event_queue_overflows")),
            unsigned_number(value.at("frame_queue_overflows")),
            unsigned_number(value.at("event_staging_capacity")),
            unsigned_number(value.at("frame_staging_capacity")),
            unsigned_number(value.at("events_collected")),
            unsigned_number(value.at("frames_collected")),
            unsigned_number(value.at("collector_calls")),
            unsigned_number(value.at("collector_ticks")),
            unsigned_number(value.at("collector_max_ticks")),
            value.at("background_collection").get<bool>(),
            unsigned_number<std::uint32_t>(value.at("collector_interval_ms"))};
}
inline Json encode(Event const& value) {
    return {{"sequence", value.sequence},
            {"id", value.id},
            {"parent_id", value.parent_id},
            {"related_id", value.related_id},
            {"frame_id", value.frame_id},
            {"begin", value.begin},
            {"end", value.end},
            {"thread", value.thread},
            {"clock_domain", value.clock_domain},
            {"kind", static_cast<unsigned>(value.kind)},
            {"category", static_cast<unsigned>(value.category)},
            {"status", static_cast<unsigned>(value.status)},
            {"text_truncated", value.text_truncated},
            {"boundary_truncated", value.boundary_truncated},
            {"value", value.value},
            {"payload", value.payload},
            {"label", text_view(value.label)},
            {"detail", text_view(value.detail)},
            {"unit", text_view(value.unit)}};
}
inline Event decode_event(Json const& value) {
    fields(value, {"sequence", "id", "parent_id", "related_id", "frame_id", "begin", "end", "thread", "clock_domain", "kind", "category",
                   "status", "text_truncated", "boundary_truncated", "value", "payload", "label", "detail", "unit"});
    Event result;
    result.sequence = unsigned_number(value.at("sequence"));
    result.id = unsigned_number(value.at("id"));
    result.parent_id = unsigned_number(value.at("parent_id"));
    result.related_id = unsigned_number(value.at("related_id"));
    result.frame_id = unsigned_number(value.at("frame_id"));
    result.begin = unsigned_number(value.at("begin"));
    result.end = unsigned_number(value.at("end"));
    result.thread = unsigned_number(value.at("thread"));
    result.clock_domain = unsigned_number<std::uint32_t>(value.at("clock_domain"));
    result.kind = enumeration<EventKind>(value.at("kind"), static_cast<std::uint8_t>(EventKind::AsyncEnd));
    result.category = enumeration<Category>(value.at("category"), static_cast<std::uint8_t>(Category::Capture));
    result.status = enumeration<Status>(value.at("status"), static_cast<std::uint8_t>(Status::Error));
    result.text_truncated = value.at("text_truncated").get<bool>();
    result.boundary_truncated = value.at("boundary_truncated").get<bool>();
    result.value = number(value.at("value"));
    auto const& payload = value.at("payload");
    if (!payload.is_array() || payload.size() != result.payload.size()) {
        throw std::invalid_argument("Invalid event payload.");
    }
    for (std::size_t index = 0; index < result.payload.size(); ++index) {
        result.payload[index] = unsigned_number(payload[index]);
    }
    fixed_text(value.at("label"), result.label);
    fixed_text(value.at("detail"), result.detail);
    fixed_text(value.at("unit"), result.unit);
    if (result.end < result.begin || result.id == 0 || result.sequence == 0 || result.clock_domain == 0) {
        throw std::invalid_argument("Invalid event identity or time interval.");
    }
    return result;
}
inline Json encode(FrameSummary const& value) {
    Json result{{"sequence", value.sequence},
                {"id", value.id},
                {"view_id", value.view_id},
                {"host_id", value.host_id},
                {"update_id", value.update_id},
                {"project_generation", value.project_generation},
                {"renderer_id", value.renderer_id},
                {"recording_id", value.recording_id},
                {"submission_id", value.submission_id},
                {"fence_value", value.fence_value},
                {"scene_image_id", value.scene_image_id},
                {"source_frame_id", value.source_frame_id},
                {"settings_revision", value.settings_revision},
                {"scene_revision", value.scene_revision},
                {"camera_revision", value.camera_revision},
                {"begin", value.begin},
                {"end", value.end},
                {"kind", static_cast<unsigned>(value.kind)},
                {"status", static_cast<unsigned>(value.status)},
                {"gpu_status", static_cast<unsigned>(value.gpu_status)},
                {"reused_image", value.reused_image},
                {"generated", value.generated},
                {"cpu_elapsed_ms", value.cpu_elapsed_ms},
                {"gpu_elapsed_ms", value.gpu_elapsed_ms},
                {"width", value.width},
                {"height", value.height},
                {"sample_begin", value.sample_begin},
                {"sample_end", value.sample_end},
                {"label", text_view(value.label)}};
    if (value.render_settings_identity != 0)
        result["render_settings_identity"] = value.render_settings_identity;
    return result;
}
inline FrameSummary decode_frame(Json const& value) {
    fields(value,
           {"sequence",
            "id",
            "view_id",
            "host_id",
            "update_id",
            "project_generation",
            "renderer_id",
            "recording_id",
            "submission_id",
            "fence_value",
            "scene_image_id",
            "source_frame_id",
            "settings_revision",
            "scene_revision",
            "camera_revision",
            "begin",
            "end",
            "kind",
            "status",
            "gpu_status",
            "reused_image",
            "generated",
            "cpu_elapsed_ms",
            "gpu_elapsed_ms",
            "width",
            "height",
            "sample_begin",
            "sample_end",
            "label"},
           {"render_settings_identity"});
    FrameSummary result;
    if (value.contains("render_settings_identity")) {
        result.render_settings_identity = unsigned_number(value.at("render_settings_identity"));
        if (result.render_settings_identity == 0)
            throw std::invalid_argument("Explicit render settings identity must be nonzero.");
    }
#define TAJS_SESSION_FRAME_ID(field) result.field = unsigned_number(value.at(#field))
    TAJS_SESSION_FRAME_ID(sequence);
    TAJS_SESSION_FRAME_ID(id);
    TAJS_SESSION_FRAME_ID(view_id);
    TAJS_SESSION_FRAME_ID(host_id);
    TAJS_SESSION_FRAME_ID(update_id);
    TAJS_SESSION_FRAME_ID(project_generation);
    TAJS_SESSION_FRAME_ID(renderer_id);
    TAJS_SESSION_FRAME_ID(recording_id);
    TAJS_SESSION_FRAME_ID(submission_id);
    TAJS_SESSION_FRAME_ID(fence_value);
    TAJS_SESSION_FRAME_ID(scene_image_id);
    TAJS_SESSION_FRAME_ID(source_frame_id);
    TAJS_SESSION_FRAME_ID(settings_revision);
    TAJS_SESSION_FRAME_ID(scene_revision);
    TAJS_SESSION_FRAME_ID(camera_revision);
    TAJS_SESSION_FRAME_ID(begin);
    TAJS_SESSION_FRAME_ID(end);
    TAJS_SESSION_FRAME_ID(sample_begin);
    TAJS_SESSION_FRAME_ID(sample_end);
#undef TAJS_SESSION_FRAME_ID
    result.kind = enumeration<FrameKind>(value.at("kind"), static_cast<std::uint8_t>(FrameKind::Display));
    result.status = enumeration<Status>(value.at("status"), static_cast<std::uint8_t>(Status::Error));
    result.gpu_status = enumeration<Status>(value.at("gpu_status"), static_cast<std::uint8_t>(Status::Error));
    result.reused_image = value.at("reused_image").get<bool>();
    result.generated = value.at("generated").get<bool>();
    result.cpu_elapsed_ms = number(value.at("cpu_elapsed_ms"));
    result.gpu_elapsed_ms = number(value.at("gpu_elapsed_ms"));
    result.width = unsigned_number<std::uint32_t>(value.at("width"));
    result.height = unsigned_number<std::uint32_t>(value.at("height"));
    fixed_text(value.at("label"), result.label);
    if (result.id == 0 || result.sequence == 0 || result.end < result.begin || result.cpu_elapsed_ms < 0.0 || result.gpu_elapsed_ms < 0.0 ||
        result.sample_end < result.sample_begin) {
        throw std::invalid_argument("Invalid frame identity, range or duration.");
    }
    return result;
}
inline void validate_manifest_size(CaptureManifest const& value) {
    constexpr std::size_t limit = 4U * 1024U * 1024U;
    std::size_t           total = 0;
    auto                  add = [&](std::string const& text) {
        if (text.size() > limit - total) {
            throw std::invalid_argument("Capture manifest exceeds its 4 MiB aggregate text bound.");
        }
        total += text.size();
    };
    add(value.application);
    add(value.session_name);
    for (auto const* map : {&value.metadata, &value.workload, &value.instrumentation}) {
        if (map->size() > 4096) {
            throw std::invalid_argument("Invalid capture metadata map.");
        }
        for (auto const& [key, text] : *map) {
            add(key);
            add(text);
        }
    }
    if (value.artifacts.size() > 4096) {
        throw std::invalid_argument("Invalid artifact list.");
    }
    for (auto const& artifact : value.artifacts) {
        add(artifact);
    }
}
inline Json encode(CaptureManifest const& value) {
    validate_manifest_size(value);
    return {{"application", value.application}, {"session_name", value.session_name},       {"metadata", value.metadata},
            {"workload", value.workload},       {"instrumentation", value.instrumentation}, {"artifacts", value.artifacts}};
}
inline CaptureManifest decode_manifest(Json const& value) {
    fields(value, {"application", "session_name", "metadata", "workload", "instrumentation", "artifacts"});
    CaptureManifest result;
    result.application = string(value.at("application"), 256);
    result.session_name = string(value.at("session_name"), 1024);
    auto read_map = [](Json const& input, auto& target) {
        if (!input.is_object() || input.size() > 4096) {
            throw std::invalid_argument("Invalid capture metadata map.");
        }
        for (auto const& [key, item] : input.items()) {
            if (key.size() > 256 || key.find('\0') != std::string::npos) {
                throw std::invalid_argument("Invalid metadata key.");
            }
            target.emplace(key, string(item));
        }
    };
    read_map(value.at("metadata"), result.metadata);
    read_map(value.at("workload"), result.workload);
    read_map(value.at("instrumentation"), result.instrumentation);
    auto const& artifacts = value.at("artifacts");
    if (!artifacts.is_array() || artifacts.size() > 4096) {
        throw std::invalid_argument("Invalid artifact list.");
    }
    for (auto const& artifact : artifacts) {
        result.artifacts.push_back(string(artifact, 4096));
    }
    validate_manifest_size(result);
    return result;
}
} // namespace tajs::diagnostics::session_json
