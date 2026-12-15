#pragma once

#include "engine/renderer/frame/frame_plan.h"

#include <string>
#include <string_view>

namespace tajs::renderer {
// Capture hosts serialize these fields from the same immutable frame packet.
// Each field is JSON. A direct FrameOptions request has no project snapshot.
struct FrameSettingsReport {
    std::string authored = "null";
    std::string inactive = "null";
    std::string requested;
    std::string effective;
    std::string providers;
    std::string fallback_reasons;
};

[[nodiscard]] FrameSettingsReport settings_report(FramePlan const& plan);
[[nodiscard]] ProviderChoice const* setting_provider(FramePlan const& plan, std::string_view key);
[[nodiscard]] std::wstring_view effective_method_label(FramePlan const& plan, std::string_view key);
[[nodiscard]] std::string_view fallback_id(FrameFallback fallback);
[[nodiscard]] std::string_view ray_geometry_id(scene::RayGeometryMode mode);
} // namespace tajs::renderer
