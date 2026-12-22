#pragma once

#include "engine/core/asset_id.h"

namespace tajs::editor {
struct MaterialPreview {
    assets::AssetId mesh{}; // Empty selects the reference sphere with both UV sets.
    bool            backlight = false;
    bool operator==(MaterialPreview const&) const = default;
};
} // namespace tajs::editor
