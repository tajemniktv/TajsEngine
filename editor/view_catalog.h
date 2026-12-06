#pragma once

#include "engine/renderer/frame/frame_options.h"

#include <algorithm>
#include <string_view>

namespace tajs::editor::view_catalog {
using renderer::Output;

enum class Group { Scene, Lighting, Geometry, Materials };

struct ViewHint {
    Output            output;
    Group             group;
    std::wstring_view summary;
    std::wstring_view legend;
    std::wstring_view keywords;
};

constexpr std::array tips{ViewHint{.output = Output::Lighting,
                                   .group = Group::Scene,
                                   .summary = L"Composited scene lighting.",
                                   .legend = L"Composited scene lighting, materials and shadows.",
                                   .keywords = L"lit final beauty raster"},
                          ViewHint{.output = Output::PathReference,
                                   .group = Group::Scene,
                                   .summary = L"Progressive reference lighting.",
                                   .legend = L"Progressive reference lighting. Samples accumulate while the camera is still.",
                                   .keywords = L"path tracing pathtraced pt ground truth"},
                          ViewHint{.output = Output::ShadowMap,
                                   .group = Group::Lighting,
                                   .summary = L"Light depth. Near is dark.",
                                   .legend = L"Directional light depth. Dark is nearer to the light.",
                                   .keywords = L"shadow depth sun"},
                          ViewHint{.output = Output::Visibility,
                                   .group = Group::Lighting,
                                   .summary = L"White lit, black occluded.",
                                   .legend = L"Direct-light visibility. White is lit, black is occluded.",
                                   .keywords = L"visibility mask shadow direct"},
                          ViewHint{.output = Output::Occlusion,
                                   .group = Group::Lighting,
                                   .summary = L"White exposed, black occluded.",
                                   .legend = L"Ambient visibility. White is exposed, black is occluded.",
                                   .keywords = L"ao ssao gtao rtao ambient occlusion"},
                          ViewHint{.output = Output::Reflections,
                                   .group = Group::Lighting,
                                   .summary = L"Reflections weighted by hit confidence.",
                                   .legend = L"Reflected light weighted by hit confidence.",
                                   .keywords = L"ssr screen hybrid specular reflections"},
                          ViewHint{.output = Output::ProbeDiffuse,
                                   .group = Group::Lighting,
                                   .summary = L"Diffuse from world-space probes.",
                                   .legend = L"Diffuse lighting reconstructed from the world-space probe cache.",
                                   .keywords = L"gi indirect diffuse probes irradiance"},
                          ViewHint{.output = Output::Depth,
                                   .group = Group::Geometry,
                                   .summary = L"Near bright, far dark (log depth).",
                                   .legend = L"Logarithmic camera depth. Near is bright, far is dark.",
                                   .keywords = L"depth z buffer distance near far"},
                          ViewHint{.output = Output::Normals,
                                   .group = Group::Geometry,
                                   .summary = L"RGB encodes world normals.",
                                   .legend = L"World-space normal XYZ is encoded in red, green and blue.",
                                   .keywords = L"normal xyz gbuffer surface"},
                          ViewHint{.output = Output::MotionVectors,
                                   .group = Group::Geometry,
                                   .summary = L"RG: motion. Black: no history.",
                                   .legend = L"Red/green show X/Y motion. Neutral gray is still, black has no history.",
                                   .keywords = L"motion vectors velocity reprojection temporal"},
                          ViewHint{.output = Output::SurfaceId,
                                   .group = Group::Geometry,
                                   .summary = L"Color from ID. Black: background.",
                                   .legend = L"Colors are hashed from entity IDs. Black is background.",
                                   .keywords = L"object id entity id surface mesh segmentation"},
                          ViewHint{.output = Output::BaseColor,
                                   .group = Group::Materials,
                                   .summary = L"Base color without lighting.",
                                   .legend = L"Material base color shown without lighting.",
                                   .keywords = L"albedo diffuse color basecolor unlit"},
                          ViewHint{.output = Output::Roughness,
                                   .group = Group::Materials,
                                   .summary = L"Black smooth, white rough.",
                                   .legend = L"Black is smooth, white is rough.",
                                   .keywords = L"roughness gloss material"},
                          ViewHint{.output = Output::Metallic,
                                   .group = Group::Materials,
                                   .summary = L"Black dielectric, white metallic.",
                                   .legend = L"Black is dielectric, white is metallic.",
                                   .keywords = L"metal metallic metalness dielectric material"},
                          ViewHint{.output = Output::Emission,
                                   .group = Group::Materials,
                                   .summary = L"Emitted light with exposure.",
                                   .legend = L"Light emitted by surfaces, shown with display exposure.",
                                   .keywords = L"emissive emission self illumination material"}};

static_assert(
    [] {
        std::array<bool, renderer::outputs.size()> found{};
        for (auto const& view : tips) {
            auto const index = static_cast<unsigned>(view.output);
            if (index >= found.size() || found[index]) {
                return false;
            }
            found[index] = true;
        }
        return std::ranges::all_of(found, [](bool covered) { return covered; });
    }(),
    "Every renderer output must have one viewport entry.");

inline ViewHint const& hint(Output output) {
    auto const found = std::ranges::find(tips, output, &ViewHint::output);
    return found == tips.end() ? tips.front() : *found;
}
} // namespace tajs::editor::view_catalog
