#include "engine/core/diagnostics/session_json.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <set>
#include <stdexcept>
#include <tuple>

namespace tajs::diagnostics {
Distribution distribution(std::vector<double> samples) {
    Distribution result;
    if (samples.empty()) {
        return result;
    }
    for (double value : samples) {
        if (!std::isfinite(value) || value < 0.0) {
            throw std::invalid_argument("Timing distributions require finite nonnegative samples.");
        }
    }
    std::sort(samples.begin(), samples.end());
    result.count = samples.size();
    long double sum = 0;
    for (double value : samples) {
        sum += value;
    }
    result.mean = static_cast<double>(sum / static_cast<long double>(samples.size()));
    // All percentiles use nearest rank, including p50. This is intentionally
    // different from averaging the two middle samples of an even-sized series.
    auto quantile = [&samples](double fraction) {
        auto const rank = static_cast<std::size_t>(std::ceil(static_cast<double>(samples.size()) * fraction));
        return samples[std::max<std::size_t>(rank, 1) - 1];
    };
    result.median = quantile(0.50);
    result.p95 = quantile(0.95);
    result.p99 = quantile(0.99);
    result.minimum = samples.front();
    result.maximum = samples.back();
    result.tails_sufficient = samples.size() >= 100;
    return result;
}
namespace {
using Samples = std::map<std::string, std::vector<double>, std::less<>>;
Samples metrics(SessionData const& session) {
    Samples              result;
    constexpr std::array names{"editor", "scene", "composition", "present_call", "display_observation"};
    for (auto const& frame : session.frames) {
        // Boundary frames and reused/generated scene records are not comparable
        // native scene workloads. UI/composition still retain their own timings.
        if (frame.begin < session.begin || frame.end > session.end ||
            (frame.kind != FrameKind::Editor && !session.manifest.includes_view(frame))) {
            continue;
        }
        if (frame.kind == FrameKind::Scene && (frame.reused_image || frame.generated)) {
            continue;
        }
        auto const key = std::string(names.at(static_cast<std::size_t>(frame.kind))) + ":" + std::string(text_view(frame.label));
        if (frame.status == Status::Valid) {
            result[key + ":cpu_elapsed_ms"].push_back(frame.cpu_elapsed_ms);
        }
        if (frame.gpu_status == Status::Valid) {
            result[key + ":gpu_elapsed_ms"].push_back(frame.gpu_elapsed_ms);
        }
    }
    for (auto const& event : session.events) {
        if (event.status != Status::Valid || event.boundary_truncated || event.begin < session.begin || event.end > session.end) {
            continue;
        }
        if (event.kind == EventKind::CpuSpan || event.kind == EventKind::CpuWait) {
            auto const key = std::string(event_kind_name(event.kind)) + ":" + std::string(category_name(event.category)) + ":" +
                             std::string(text_view(event.label)) + ":inclusive_ms";
            result[key].push_back(static_cast<double>(event.end - event.begin) * 1000.0 / static_cast<double>(session.clock_frequency));
        }
    }
    return result;
}
void compare_map(std::string_view group, auto const& before, auto const& after, std::vector<std::string>& differences) {
    std::set<std::string> keys;
    for (auto const& [key, value] : before) {
        static_cast<void>(value);
        keys.insert(key);
    }
    for (auto const& [key, value] : after) {
        static_cast<void>(value);
        keys.insert(key);
    }
    for (auto const& key : keys) {
        auto const left = before.find(key);
        auto const right = after.find(key);
        if (left == before.end() || right == after.end() || left->second != right->second) {
            differences.push_back(std::string(group) + "." + key + " differs or is missing");
        }
    }
}
bool missing(auto const& values, std::string_view key) {
    auto const found = values.find(key);
    return found == values.end() || found->second.empty() || found->second == "unknown" || found->second == "unavailable";
}
bool missing_hash(auto const& values, std::string_view key) {
    auto const found = values.find(key);
    return found == values.end() || found->second.size() != 64 ||
           !std::all_of(found->second.begin(), found->second.end(), [](unsigned char digit) {
               return (digit >= '0' && digit <= '9') || (digit >= 'a' && digit <= 'f') || (digit >= 'A' && digit <= 'F');
           });
}
bool scene_workload_frame(SessionData const& session, FrameSummary const& frame) {
    return frame.kind == FrameKind::Scene && session.manifest.includes_view(frame) && frame.status == Status::Valid &&
           !frame.reused_image && !frame.generated && frame.end >= session.begin && frame.begin <= session.end;
}
unsigned settings_identity_modes(SessionData const& session) {
    unsigned modes = 0;
    for (auto const& frame : session.frames)
        if (scene_workload_frame(session, frame))
            modes |= frame.render_settings_identity != 0 ? 2U : 1U;
    return modes;
}
void check_scene_workload(SessionData const& session, std::string_view side, std::vector<std::string>& differences) {
    auto const failed_frame = std::any_of(session.frames.begin(), session.frames.end(), [&session](auto const& frame) {
        return frame.end >= session.begin && frame.begin <= session.end &&
               (frame.status == Status::Error || frame.status == Status::Canceled || frame.status == Status::Dropped ||
                frame.gpu_status == Status::Error || frame.gpu_status == Status::Canceled || frame.gpu_status == Status::Dropped);
    });
    auto const failed_event = std::any_of(session.events.begin(), session.events.end(), [&session](auto const& event) {
        return event.begin >= session.begin && event.begin <= session.end &&
               (event.status == Status::Error || ((event.kind == EventKind::Submission || event.kind == EventKind::Presentation) &&
                                                  (event.status == Status::Canceled || event.status == Status::Dropped)));
    });
    if (failed_frame || failed_event) {
        differences.push_back(
            std::string(side) +
            " session contains failed/canceled work or an error diagnostic; timings are observations, not successful-output benchmarks");
    }
    struct View {
        std::set<Id>                                      settings, render_settings, scenes, cameras, projects, renderers;
        std::set<std::pair<std::uint32_t, std::uint32_t>> extents;
        std::set<std::uint64_t>                           sample_batches;
        std::uint64_t                                     last_sample_end = 0;
        bool                                              sample_reset = false;
    };
    std::map<std::pair<Id, Id>, View> views;
    for (auto const& frame : session.frames) {
        if (!scene_workload_frame(session, frame)) {
            continue;
        }
        // A renderer with no host/view context remains a separate population;
        // do not silently merge thumbnails, previews and the main scene.
        auto const key = frame.view_id != 0 ? std::pair(frame.host_id, frame.view_id) : std::pair(Id{0}, frame.renderer_id);
        auto&      view = views[key];
        if (frame.settings_revision) {
            view.settings.insert(frame.settings_revision);
        }
        if (frame.render_settings_identity) {
            view.render_settings.insert(frame.render_settings_identity);
        }
        if (frame.scene_revision) {
            view.scenes.insert(frame.scene_revision);
        }
        if (frame.camera_revision) {
            view.cameras.insert(frame.camera_revision);
        }
        if (frame.project_generation) {
            view.projects.insert(frame.project_generation);
        }
        if (frame.renderer_id) {
            view.renderers.insert(frame.renderer_id);
        }
        view.extents.emplace(frame.width, frame.height);
        if (frame.sample_end > frame.sample_begin) {
            view.sample_batches.insert(frame.sample_end - frame.sample_begin);
            if (frame.sample_begin < view.last_sample_end) {
                view.sample_reset = true;
            }
            view.last_sample_end = frame.sample_end;
        }
    }
    auto issue = [&differences, side](std::string message) {
        differences.push_back(std::string(side) + " session: " + std::move(message));
    };
    if (views.size() > 1) {
        issue("multiple scene views/renderers require explicit per-view comparison; aggregate scene timing is ambiguous");
    }
    for (auto const& [key, view] : views) {
        auto const label = "view " + std::to_string(key.first) + ":" + std::to_string(key.second) + " ";
        if (view.settings.size() > 1 || view.render_settings.size() > 1) {
            issue(label + "changes render settings during capture");
        }
        if (view.scenes.size() > 1) {
            issue(label + "changes scene state during capture");
        }
        if (view.cameras.size() > 1) {
            issue(label + "changes camera during capture");
        }
        if (view.projects.size() > 1 || view.renderers.size() > 1) {
            issue(label + "replaces its project or renderer during capture");
        }
        if (view.extents.size() > 1) {
            issue(label + "changes render extent during capture");
        }
        if (view.sample_batches.size() > 1) {
            issue(label + "changes path sample batch size during capture");
        }
        if (view.sample_reset) {
            issue(label + "resets path accumulation during capture");
        }
    }
    // Explicit configuration events are evidence even if a corresponding scene
    // frame was dropped, canceled, or a change was immediately reverted.
    std::set<Id> setting_events;
    bool         instrumentation_changed = false;
    for (auto const& event : session.events) {
        if (event.status != Status::Valid || event.begin < session.begin || event.begin > session.end) {
            continue;
        }
        auto const label = std::string_view(text_view(event.label));
        if ((event.kind == EventKind::Lifecycle || event.kind == EventKind::Instant) && event.category == Category::Capture &&
            label == "Diagnostics settings changed") {
            instrumentation_changed = true;
        }
        if ((event.kind == EventKind::Lifecycle || event.kind == EventKind::Instant) && event.category == Category::Scene &&
            (label == "Render settings changed" || label == "Project settings changed") && event.related_id != 0) {
            setting_events.insert(event.related_id);
        }
    }
    if (!setting_events.empty()) {
        issue("render/project settings changed inside the capture interval");
    }
    if (instrumentation_changed) {
        issue("diagnostics instrumentation policy changed inside the capture interval");
    }
}
session_json::Json encode_distribution(Distribution const& value) {
    return {{"count", value.count}, {"mean", value.mean},       {"median", value.median},   {"p95", value.p95},
            {"p99", value.p99},     {"minimum", value.minimum}, {"maximum", value.maximum}, {"tails_sufficient", value.tails_sufficient}};
}
} // namespace

SessionComparison compare_sessions(SessionData const& before, SessionData const& after) {
    using namespace session_json;
    SessionComparison result;
    result.before_manifest = before.manifest;
    result.after_manifest = after.manifest;
    if (before.version != session_schema_version || after.version != session_schema_version || !before.complete || !after.complete) {
        result.differences.push_back("Unsupported version or incomplete session");
    }
    if (before.truncated || after.truncated || before.dropped_events || after.dropped_events || before.dropped_frames ||
        after.dropped_frames) {
        result.differences.push_back("A session has incomplete recorder coverage");
    }
    if (before.statistics_end.contention_drops > before.statistics_begin.contention_drops ||
        after.statistics_end.contention_drops > after.statistics_begin.contention_drops) {
        result.differences.push_back("Recorder contention dropped measurements");
    }
    if (before.statistics_end.event_queue_overflows > before.statistics_begin.event_queue_overflows ||
        before.statistics_end.frame_queue_overflows > before.statistics_begin.frame_queue_overflows ||
        after.statistics_end.event_queue_overflows > after.statistics_begin.event_queue_overflows ||
        after.statistics_end.frame_queue_overflows > after.statistics_begin.frame_queue_overflows) {
        result.differences.push_back("Recorder staging capacity overflowed during capture");
    }
    auto connection_changed = [](CaptureManifest const& manifest) {
        auto const found = manifest.instrumentation.find("tracy_connection_changed");
        return found != manifest.instrumentation.end() && found->second == "true";
    };
    if (connection_changed(before.manifest) || connection_changed(after.manifest)) {
        result.differences.push_back(
            "Tracy connection changed during capture; detailed CPU coverage and observer conditions are discontinuous");
    }
    for (auto const* key : {"scene", "camera", "settings", "extent", "cache_state", "phase"}) {
        if (missing(before.manifest.workload, key) || missing(after.manifest.workload, key)) {
            result.differences.push_back(std::string("Missing exact workload identity: ") + key);
        }
    }
    compare_map("workload", before.manifest.workload, after.manifest.workload, result.differences);
    for (auto const* key : {"executable_sha256", "shader_sha256"}) {
        if (missing_hash(before.manifest.metadata, key) || missing_hash(after.manifest.metadata, key)) {
            result.differences.push_back(std::string("Missing exact build artifact identity: ") + key);
        } else if (before.manifest.metadata.at(key) != after.manifest.metadata.at(key)) {
            result.identity_changes.push_back(std::string(key) + " changed (expected for a code comparison)");
        }
    }
    // A project path alone is not asset identity. Native/material/import edits
    // must not silently compare as the same scene merely because its path matches.
    auto content_hash = [](CaptureManifest const& manifest) -> std::string {
        if (!missing_hash(manifest.workload, "scene_content_sha256")) {
            return manifest.workload.at("scene_content_sha256");
        }
        if (!missing_hash(manifest.metadata, "project_sha256")) {
            return manifest.metadata.at("project_sha256");
        }
        return {};
    };
    auto const left_content = content_hash(before.manifest), right_content = content_hash(after.manifest);
    if (left_content.empty() || right_content.empty()) {
        result.differences.push_back("Missing scene/asset content SHA-256 identity");
    } else if (left_content != right_content) {
        result.differences.push_back("Scene/asset content SHA-256 differs");
    }
    for (auto const* key : {"device", "driver", "build_configuration"}) {
        if (missing(before.manifest.metadata, key) || missing(after.manifest.metadata, key)) {
            result.differences.push_back(std::string("Missing environment identity: ") + key);
        } else if (before.manifest.metadata.at(key) != after.manifest.metadata.at(key)) {
            result.differences.push_back(std::string("Environment differs: ") + key);
        }
    }
    // Source revisions are allowed to differ for a before/after code comparison.
    // Record them in the manifests; never silently equate unknown workloads.
    compare_map("instrumentation", before.manifest.instrumentation, after.manifest.instrumentation, result.differences);
    if (encode(before.settings) != encode(after.settings)) {
        result.differences.push_back("Native instrumentation settings differ");
    }
    if (before.clock_name != after.clock_name || before.clock_frequency != after.clock_frequency ||
        before.clock_domain != after.clock_domain) {
        result.differences.push_back("CPU clock provider/frequency differs");
    }
    if (before.manifest.application != after.manifest.application) {
        result.differences.push_back("Application identity differs");
    }
    // Legacy v1 frames stored a render-options hash in settings_revision.
    // New frames retain the local host revision and carry that hash separately.
    // Never equate captures across the two meanings, even if numeric IDs match.
    auto const before_mode = settings_identity_modes(before), after_mode = settings_identity_modes(after);
    if (before_mode == 3 || after_mode == 3 || (before_mode != 0 && after_mode != 0 && before_mode != after_mode)) {
        result.differences.push_back("Legacy and explicit render settings identity semantics cannot be mixed");
    }
    check_scene_workload(before, "Before", result.differences);
    check_scene_workload(after, "After", result.differences);
    auto                  left = metrics(before);
    auto                  right = metrics(after);
    std::set<std::string> names;
    for (auto const& [key, value] : left) {
        static_cast<void>(value);
        names.insert(key);
    }
    for (auto const& [key, value] : right) {
        static_cast<void>(value);
        names.insert(key);
    }
    for (auto const& name : names) {
        MetricComparison metric;
        metric.metric = name;
        metric.before = distribution(left[name]);
        metric.after = distribution(right[name]);
        if (metric.before.count == 0 || metric.after.count == 0) {
            result.differences.push_back("Metric missing valid observations: " + name);
        } else {
            metric.median_delta = metric.after.median - metric.before.median;
            if (metric.before.median > 0) {
                auto const percent = metric.median_delta * 100.0 / metric.before.median;
                if (std::isfinite(percent)) {
                    metric.median_delta_percent = percent;
                }
            }
        }
        result.metrics.push_back(std::move(metric));
    }
    if (result.metrics.empty()) {
        result.differences.push_back("No comparable valid timing observations");
    }
    result.comparable = result.differences.empty();
    return result;
}
std::string comparison_json(SessionComparison const& comparison) {
    using session_json::Json;
    Json document{{"format", "tajs.diagnostics.comparison"},
                  {"version", 1U},
                  {"comparable", comparison.comparable},
                  {"quantile_method", "nearest_rank"},
                  {"tail_minimum_samples", 100U},
                  {"differences", comparison.differences},
                  {"metrics", Json::array()}};
    document["identity_changes"] = comparison.identity_changes;
    document["before_manifest"] = session_json::encode(comparison.before_manifest);
    document["after_manifest"] = session_json::encode(comparison.after_manifest);
    for (auto const& metric : comparison.metrics) {
        document["metrics"].push_back(
            {{"metric", metric.metric},
             {"before", encode_distribution(metric.before)},
             {"after", encode_distribution(metric.after)},
             {"median_delta_ms", metric.median_delta},
             {"median_delta_percent", metric.median_delta_percent ? Json(*metric.median_delta_percent) : Json(nullptr)}});
    }
    return document.dump(2);
}
} // namespace tajs::diagnostics
