#pragma once

#include "engine/renderer/frame/frame_options.h"

#include <algorithm>
#include <string_view>

namespace tajs::editor::view_catalog
    {
    using renderer::Output;

    enum class Group { Scene, Lighting, Geometry, Materials };

    struct ViewHint
        {
        Output            output;
        Group             group;
        std::wstring_view summary;
        std::wstring_view legend;
        std::wstring_view keywords;
        };

    constexpr std::array tips{
            ViewHint{
            Output::Lighting,
            Group::Scene,
            L"Composited scene lighting.",
            L"Composited scene lighting, materials and shadows.",
            L"lit final beauty raster"
            },
            ViewHint{
            Output::PathReference,
            Group::Scene,
            L"Progressive reference lighting.",
            L"Progressive reference lighting. Samples accumulate while the camera is still.",
            L"path tracing pathtraced pt ground truth"
            },
            ViewHint{
            Output::ShadowMap,
            Group::Lighting,
            L"Light depth. Near is dark.",
            L"Directional light depth. Dark is nearer to the light.",
            L"shadow depth sun"
            },
            ViewHint{
            Output::Visibility,
            Group::Lighting,
            L"White lit, black occluded.",
            L"Direct-light visibility. White is lit, black is occluded.",
            L"visibility mask shadow direct"
            },
            ViewHint{
            Output::Occlusion,
            Group::Lighting,
            L"White exposed, black occluded.",
            L"Ambient visibility. White is exposed, black is occluded.",
            L"ao ssao gtao rtao ambient occlusion"
            },
            ViewHint{
            Output::Reflections,
            Group::Lighting,
            L"Reflections weighted by hit confidence.",
            L"Reflected light weighted by hit confidence.",
            L"ssr screen hybrid specular reflections"
            },
            ViewHint{
            Output::ProbeDiffuse,
            Group::Lighting,
            L"Diffuse from world-space probes.",
            L"Diffuse lighting reconstructed from the world-space probe cache.",
            L"gi indirect diffuse probes irradiance"
            },
            ViewHint{
            Output::Depth,
            Group::Geometry,
            L"Near bright, far dark (log depth).",
            L"Logarithmic camera depth. Near is bright, far is dark.",
            L"depth z buffer distance near far"
            },
            ViewHint{
            Output::Normals,
            Group::Geometry,
            L"RGB encodes world normals.",
            L"World-space normal XYZ is encoded in red, green and blue.",
            L"normal xyz gbuffer surface"
            },
            ViewHint{
            Output::MotionVectors,
            Group::Geometry,
            L"RG: motion. Black: no history.",
            L"Red/green show X/Y motion. Neutral gray is still, black has no history.",
            L"motion vectors velocity reprojection temporal"
            },
            ViewHint{
            Output::SurfaceId,
            Group::Geometry,
            L"Color from ID. Black: background.",
            L"Colors are hashed from entity IDs. Black is background.",
            L"object id entity id surface mesh segmentation"
            },
            ViewHint{
            Output::BaseColor,
            Group::Materials,
            L"Base color without lighting.",
            L"Material base color shown without lighting.",
            L"albedo diffuse color basecolor unlit"
            },
            ViewHint{
            Output::Roughness,
            Group::Materials,
            L"Black smooth, white rough.",
            L"Black is smooth, white is rough.",
            L"roughness gloss material"
            },
            ViewHint{
            Output::Metallic,
            Group::Materials,
            L"Black dielectric, white metallic.",
            L"Black is dielectric, white is metallic.",
            L"metal metallic metalness dielectric material"
            },
            ViewHint{
            Output::Emission,
            Group::Materials,
            L"Emitted light with exposure.",
            L"Light emitted by surfaces, shown with display exposure.",
            L"emissive emission self illumination material"
            }
            };

    static_assert(
                  []
                      {
                      std::array < bool, renderer::outputs . size() > found{};
                      for (auto const & view : tips)
                          {
                          auto const index = static_cast <unsigned>(view . output);
                          if (index >= found . size() || found[index])
                              {
                              return false;
                              }
                          found[index] = true;
                          }
                      return std::ranges::all_of(found, [](bool covered) { return covered; });
                      }(),
                  "Every renderer output must have one viewport entry."
                 );

    inline ViewHint const & hint(Output output)
        {
        auto const found = std::ranges::find(tips, output, &ViewHint::output);
        return found == tips . end() ? tips . front() : *found;
        }
    } // namespace tajs::editor::view_catalog
