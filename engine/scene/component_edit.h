#pragma once

#include "engine/scene/components.h"

namespace tajs::scene
    {
    enum class ComponentOperation { Attach, Remove, Activate };

    void edit_entity_component(
            LevelDocument &               document,
            EntityId                      entity,
            ComponentOperation            operation,
            std::string_view              kind,
            assets::AssetId               reference = {},
            const std::filesystem::path & source    = {}
            );
    } // namespace tajs::scene
