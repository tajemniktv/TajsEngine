#pragma once

#include "engine/renderer/frame/frame_options.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace tajs::renderer {
// Disjoint camera contributions. Environment radiance, direct visibility and
// ambient visibility are inputs to these estimators, never extra summands.
enum class TransportTerm : unsigned {
    Unlit,
    Emission,
    DirectDiffuse,
    DirectSpecular,
    IndirectDiffuse,
    IndirectSpecular,
    Transmission,
    Media,
    Background,
    Count
};
inline constexpr std::array<std::string_view, static_cast<unsigned>(TransportTerm::Count)> transport_names{
    "unlit",        "surface_emission",    "direct_diffuse",    "direct_specular", "indirect_diffuse", "indirect_specular",
    "transmission", "participating_media", "visible_background"};

using TransportMask = std::uint32_t;
constexpr TransportMask transport_bit(TransportTerm term) { return 1U << static_cast<unsigned>(term); }

constexpr TransportMask transport_terms(FrameOptions const& frame) {
    if (frame.output != Output::Lighting && frame.output != Output::PathReference)
        return 0;
    using enum TransportTerm;
    // Unlit color is part of surface appearance even for a view with every
    // optional term switched off.
    return transport_bit(Unlit) | (frame.surface_emission ? transport_bit(Emission) : 0U) |
           (frame.direct_diffuse ? transport_bit(DirectDiffuse) : 0U) | (frame.direct_specular ? transport_bit(DirectSpecular) : 0U) |
           (frame.diffuse_indirect != scene::DiffuseIndirect::Off ? transport_bit(IndirectDiffuse) : 0U) |
           (frame.specular_indirect != scene::SpecularIndirect::Off ? transport_bit(IndirectSpecular) : 0U) |
           (frame.transmission ? transport_bit(Transmission) : 0U) | (frame.participating_media ? transport_bit(Media) : 0U) |
           (frame.visible_background ? transport_bit(Background) : 0U);
}

enum class TransportSupport { Supported, Overlap, IncorrectCoverage, SplitUnavailable };

// An estimator owns a set of terms independently of how the primary hit was
// obtained. Replacement and MIS operate inside an owner. A new combination
// needs both a valid partition and a producer for each partial radiance image.
struct TransportPlan {
    TransportMask surface = 0;
    TransportMask paths = 0;

    [[nodiscard]] constexpr TransportSupport support(TransportMask required) const {
        if (surface & paths)
            return TransportSupport::Overlap;
        if ((surface | paths) != required)
            return TransportSupport::IncorrectCoverage;
        if (surface && paths)
            return TransportSupport::SplitUnavailable;
        return TransportSupport::Supported;
    }
    [[nodiscard]] constexpr std::string_view owner(TransportTerm term) const {
        auto const bit = transport_bit(term);
        return (surface & bit) ? "surface" : (paths & bit) ? "path" : "off";
    }
};
} // namespace tajs::renderer
