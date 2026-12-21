#pragma once

#include "engine/assets/asset_database.h"
#include "engine/assets/import_review.h"

#include <span>

namespace tajs::assets {
// Prepare the edited payload and provenance together before the database validates and publishes them.
std::optional<std::string> edit_import_material(AssetRecord const& record, MaterialAsset& replacement, std::string_view property,
                                                bool reset);

MaterialAsset merge_import_material(AssetRecord const* old, MaterialAsset incoming, ImportProvenance& output, ImportReview& review,
                                    ImportDecisions const& decisions, std::span<std::string const> missing_bindings,
                                    std::string_view source_key = {});
} // namespace tajs::assets
