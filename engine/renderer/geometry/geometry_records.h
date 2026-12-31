#pragma once

#include "engine/scene/render_world.h"

#include <cstdint>
#include <span>
#include <stdexcept>
#include <unordered_map>
#include <vector>

namespace tajs::renderer {
// Logical identity is local to the evaluated world. Pages, pose and material
// bindings are replaceable products of the section, never part of its key.
struct GeometryPlacement {
    scene::EntityId entity, foliage_owner;
    bool operator==(GeometryPlacement const&) const = default;
};
struct GeometrySection {
    GeometryPlacement placement;
    unsigned          primitive;
    bool operator==(GeometrySection const&) const = default;
};
using GeometryReaders = scene::GeometryReaders;
struct GeometryRow {
    std::uint64_t   placement, section;
    GeometryReaders readers;
    // Compact slot of the only ray reader for this camera page's section.
    // Recomputed for the publication, independently of draw order.
    std::uint32_t ray_source = ~0U;
};

// Staged alongside the draw publication. Handles survive regrouping and page
// replacement. Deleted records are absent from the next table and their IDs
// are never recycled. No device resources are retained by the table.
class GeometryRecords {
    struct Hash {
        std::size_t operator()(GeometryPlacement const& key) const noexcept {
            return std::hash<std::uint64_t>{}(key.entity * 0x9e3779b97f4a7c15ULL + key.foliage_owner);
        }
        std::size_t operator()(GeometrySection const& key) const noexcept {
            return (*this)(key.placement) ^ (std::size_t(key.primitive) * 0x85ebca6bU);
        }
    };
    std::unordered_map<GeometryPlacement, std::uint64_t, Hash> placements_;
    std::unordered_map<GeometrySection, std::uint64_t, Hash>   sections_;
    std::vector<GeometryRow>                                   rows_;
    std::vector<unsigned>                                      ray_rows_;
    bool                                                       has_receiver_sources_ = false;
    std::uint64_t                                              next_ = 1;

public:
    [[nodiscard]] std::span<GeometryRow const> rows() const { return rows_; }
    // Compact traversal slot to surface row. Filtering in publication order preserves ties.
    [[nodiscard]] std::span<unsigned const> ray_rows() const { return ray_rows_; }
    [[nodiscard]] bool has_receiver_sources() const { return has_receiver_sources_; }

    [[nodiscard]] GeometryRecords stage(std::span<scene::EvaluatedStaticMeshSection const> publication) const {
        if (publication.size() > UINT32_MAX)
            throw std::overflow_error("Too many surface rows.");
        GeometryRecords result;
        struct Source {
            std::uint32_t slot = ~0U;
            bool          seen = false;
        };
        std::unordered_map<std::uint64_t, Source> sources;
        result.next_ = next_;
        result.rows_.reserve(publication.size());
        auto handle = [&](auto const& key, auto const& old, auto& current) {
            auto [it, inserted] = current.try_emplace(key);
            if (inserted) {
                auto const prior = old.find(key);
                it->second = prior == old.end() ? result.next_++ : prior->second;
            }
            return it->second;
        };
        for (auto const& row : publication) {
            GeometryPlacement const placement{row.id, row.foliage_owner};
            GeometrySection const   section{placement, row.primitive};
            result.rows_.push_back(
                {handle(placement, placements_, result.placements_), handle(section, sections_, result.sections_), row.membership()});
            if (result.rows_.back().readers.rays)
                result.ray_rows_.push_back(static_cast<unsigned>(result.rows_.size() - 1));
            if (row.mesh_page && row.readers.camera && !row.readers.rays && !row.map_caster())
                sources.try_emplace(result.rows_.back().section);
        }
        if (!sources.empty()) {
            for (unsigned slot = 0; slot < result.ray_rows_.size(); ++slot) {
                auto const  i = result.ray_rows_[slot];
                auto const& row = result.rows_[i];
                auto        it = sources.find(row.section);
                if (it == sources.end())
                    continue;
                // Multiple eligible rows cannot certify a unique source.
                auto& source = it->second;
                source.slot = !source.seen && !publication[i].mesh_page ? slot : ~0U;
                source.seen = true;
            }
            for (auto& row : result.rows_) {
                if (row.readers.camera && !row.readers.rays && !row.readers.caster) {
                    if (auto it = sources.find(row.section); it != sources.end()) {
                        row.ray_source = it->second.slot;
                        result.has_receiver_sources_ |= row.ray_source != ~0U;
                    }
                }
            }
        }
        return result;
    }
};
} // namespace tajs::renderer
