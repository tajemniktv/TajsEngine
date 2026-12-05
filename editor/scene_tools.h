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

    std::vector <OutlinerEntry> scene_outliner(const scene::LevelDocument & document);

    struct ViewportScene
        {
        std::optional <scene::LevelDocument> preview;
        std::vector <std::uint8_t>           hidden;

        bool is_hidden(std::size_t object) const { return !hidden . empty() && hidden[object] != 0; }

        const scene::LevelDocument & document(const scene::LevelDocument & authored) const
            {
            return preview ? *preview : authored;
            }
        };

    ViewportScene viewport_scene(const scene::LevelDocument & authored, const std::unordered_set <scene::EntityId> & hidden);

    scene::EntityId pick_object(
            const scene::EvaluatedWorld & world,
            const scene::Camera &         camera,
            float                         x,
            float                         y,
            float                         width,
            float                         height
            );
    scene::Bounds entity_bounds(const scene::EvaluatedWorld & world, scene::EntityId entity, DirectX::FXMMATRIX transform);
    std::optional <DirectX::XMFLOAT3> viewport_plane_point(
            const scene::Camera & camera,
            DirectX::XMFLOAT2     pixel,
            DirectX::XMFLOAT2     viewport,
            DirectX::XMFLOAT3     point,
            DirectX::XMFLOAT3     normal
            );
    std::wstring wide(std::string_view text);
    std::string  utf8(std::wstring_view text);
    } // namespace tajs::editor
