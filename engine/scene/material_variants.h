#pragma once

#include "engine/assets/asset_database.h"

#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace tajs::scene {
struct MaterialVariantChoice {
    std::string name, key;
};

struct MaterialVariantOptions {
    std::vector<MaterialVariantChoice> choices;
    // Empty key means the imported defaults; nullopt means custom/mixed slots.
    std::optional<std::string> selected_key{std::string{}};
};

MaterialVariantOptions material_variant_options(EntityWorld const& graph, assets::AssetDatabase const& database, EntityId root);
// Apply a source variant across the selected subtree. Empty key restores default
// slots. The result uses ordinary durable material overrides and no playback state.
bool apply_material_variant(EntityWorld& graph, assets::AssetDatabase const& database, EntityId root, std::string_view key);
} // namespace tajs::scene
