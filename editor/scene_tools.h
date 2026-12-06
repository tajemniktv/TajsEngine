#pragma once

#include "engine/scene/evaluated_world.h"

#include <optional>
#include <string_view>
#include <unordered_set>

namespace tajs::editor
    {
    struct OutlinerEntry
        {
        std::size_t object;
        unsigned    depth;
        };

    std::vector <OutlinerEntry> scene_outliner(scene::LevelDocument const & document);

    struct ViewportScene
        {
        std::optional <scene::LevelDocument> preview;
        std::vector <std::uint8_t>           hidden;

        [[nodiscard]] bool is_hidden(std::size_t object) const { return object < hidden . size() && hidden[object] != 0U; }

        [[nodiscard]] scene::LevelDocument const & document(scene::LevelDocument const & authored) const
            {
            return preview ? *preview : authored;
            }
        };

    ViewportScene viewport_scene(scene::LevelDocument const & authored, std::unordered_set <scene::EntityId> const & hidden);

    scene::EntityId pick_object(
            scene::EvaluatedWorld const & world,
            scene::Camera const &         camera,
            float                         x,
            float                         y,
            float                         width,
            float                         height
            );
    scene::Bounds entity_bounds(scene::EvaluatedWorld const & world, scene::EntityId entity, DirectX::FXMMATRIX transform);
    std::optional <DirectX::XMFLOAT3> viewport_plane_point(
            scene::Camera const & camera,
            DirectX::XMFLOAT2     pixel,
            DirectX::XMFLOAT2     viewport,
            DirectX::XMFLOAT3     point,
            DirectX::XMFLOAT3     normal
            );
    std::wstring wide(std::string_view text);
    std::string  utf8(std::wstring_view text);
    } // namespace tajs::editor
