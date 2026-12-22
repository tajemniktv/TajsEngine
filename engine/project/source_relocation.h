#pragma once
#include "engine/assets/asset_database.h"
#include "engine/platform/native_file_transaction.h"

#include <stdexcept>

namespace tajs::scene {
// Both the saved and working revision may depend on the moved item.
inline void validate_source_move(std::filesystem::path const& source, assets::ImportProvenance const& provenance,
                                 std::filesystem::path const& from, std::filesystem::path const& to) {
    using namespace project::native_files;
    auto const next = path_after_folder_move(source, from, to);
    if (next && !same_path(next->extension(), source.extension()))
        throw std::invalid_argument("Keep the import source extension or use Relink.");
    for (auto const& part : provenance.source_files()) {
        if (same_path(part.path, provenance.inputs.empty() ? provenance.snapshot.primary : source.filename()))
            continue;
        auto const original = (source.parent_path() / part.path).lexically_normal();
        auto const target = ((next ? *next : source).parent_path() / part.path).lexically_normal();
        if (!same_path(path_after_folder_move(original, from, to).value_or(original), target))
            throw std::invalid_argument("Move the containing folder to keep " + path_text(source.filename()) + " linked to " +
                                        path_text(part.path) + ".");
    }
}
} // namespace tajs::scene
