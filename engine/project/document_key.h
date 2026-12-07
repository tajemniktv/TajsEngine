#pragma once

#include "engine/core/asset_id.h"

namespace tajs::scene {
enum class DocumentKind { Level, Asset, ProjectSettings };

struct DocumentKey {
    DocumentKind    kind;
    assets::AssetId id;

    bool operator==(DocumentKey const&) const = default;
};
} // namespace tajs::scene
