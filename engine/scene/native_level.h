#pragma once

#include "engine/scene/render_settings.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace tajs::scene
    {
    struct NativeLevel
        {
        assets::AssetId id{};
        std::string     name;
        std::uint64_t   revision = 1;
        LevelDocument   document;
        };

    struct MeshSlotReference
        {
        assets::AssetId mesh;
        std::string     slot;
        EntityId        entity;
        assets::AssetId material;
        };

    struct NativeGraphReferences
        {
        std::vector <assets::AssetId>   dependencies;
        std::vector <MeshSlotReference> mesh_slots;
        };

    struct NativeLevelMetadata
        {
        assets::AssetId                 id;
        std::string                     name;
        std::uint64_t                   revision;
        std::vector <assets::AssetId>   dependencies{};
        std::vector <MeshSlotReference> mesh_slots{};
        };

    std::string         encode_render_settings(RenderSettingsLayer const & layer);
    RenderSettingsLayer decode_render_settings(std::string_view source);
    void                set_level_render_settings(LevelDocument & document, RenderSettings const & values);

    std::string         encode_native_level(NativeLevel const & level);
    NativeLevel         decode_native_level(std::string_view source);
    NativeLevelMetadata inspect_native_level(std::string_view source);

    // Reusable compositions store the same entity graph without level settings.
    std::string           encode_native_graph(LevelDocument const & document);
    LevelDocument         decode_native_graph(std::string_view source);
    NativeGraphReferences inspect_native_graph_references(std::string_view source);
    } // namespace tajs::scene
