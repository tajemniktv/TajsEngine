#pragma once

#include "engine/renderer/frame/frame_plan.h"
#include "engine/renderer/materials/material_mip_stats.h"

#include <optional>
#include <string>
#include <string_view>

namespace tajs::renderer {
// Capture hosts serialize these fields from the same immutable frame packet.
// Each field is JSON. A direct FrameOptions request has no project snapshot.
struct FrameSettingsReport {
    std::string authored = "null";
    std::string inactive = "null";
    // Changes relative to projected project intent, before any provider constraints.
    std::string view_overrides = "null";
    std::string requested;
    std::string capabilities;
    std::string denied_resources;
    std::string effective;
    std::string providers;
    std::string fallback_reasons;
};

// Publication precedes pass admission. Residency can have a reason even
// when the requested output has no effective settings.
struct MaterialMipPolicy {
    std::string_view     id;
    std::wstring_view    label;
    std::optional<Stage> full_chain_reader{};
};
[[nodiscard]] MaterialMipPolicy material_mip_policy(FramePlan const& plan);
struct MaterialMipPinLabel {
    std::string_view  id;
    std::wstring_view label;
};
[[nodiscard]] MaterialMipPinLabel material_mip_pin_label(MaterialMipPin pin);
[[nodiscard]] FrameSettingsReport settings_report(FramePlan const& plan);
[[nodiscard]] ProviderChoice const* setting_provider(FramePlan const& plan, std::string_view key);
[[nodiscard]] std::wstring_view effective_method_label(FramePlan const& plan, std::string_view key);
[[nodiscard]] std::string_view fallback_id(FrameFallback fallback);
[[nodiscard]] std::string_view ray_geometry_id(scene::RayGeometryMode mode);
} // namespace tajs::renderer
