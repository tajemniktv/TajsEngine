#pragma once
#include "engine/assets/native_import.h"

#include <nlohmann/json.hpp>
#include <set>

namespace tajs::assets {
class ImportCorrespondence {
public:
    ImportCorrespondence(NativeImportProposal& proposal, AssetDatabase const& original, AssetId group, ModelSource& model);
    AssetId borrowed(std::string const& key) const;
    std::string mapping_key(std::string const& key) const { return proposal.review.rows.at(rows_.at(key)).key; }
    void describe(std::string const& key, AssetRecord const& record);
    void validate_mesh(StaticMeshAsset const& mesh, std::string const& name, AssetDatabase const& staged);
    std::string state() const;
    NativeImportProposal& proposal;

private:
    std::map<AssetId, std::string>     target_rows_;
    std::map<std::string, AssetId>     references_;
    std::map<std::string, std::size_t> rows_;
    nlohmann::json                     mappings_ = nlohmann::json::object();
};

// Slot continuity is scoped to one mesh. A section ordinal never proves correspondence.
class ImportSlots {
public:
    ImportSlots(ImportCorrespondence* plan, AssetRecord const* previous, ModelMeshSource const& entry, ModelSource const& model);
    unsigned resolve(StaticMeshAsset& mesh, std::size_t index, std::string const& key, std::string const& name, AssetId material);
    std::string state() const;

private:
    ImportCorrespondence*              plan_;
    ModelMeshSource const&             entry_;
    ModelSource const&                 model_;
    nlohmann::json                     prior_ = nlohmann::json::object();
    nlohmann::json                     next_ = nlohmann::json::object();
    std::map<std::size_t, std::string> signatures_;
    std::map<std::string, unsigned>    counts_;
    std::set<std::string>              used_;
    unsigned                           old_count_ = 0;
    bool                               unchanged_ = false;
};
} // namespace tajs::assets
