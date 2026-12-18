#pragma once

#include "engine/scene/render_world.h"

#include <cstdint>
#include <span>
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
struct GeometryReaders {
    bool camera, caster, rays;
    bool operator==(GeometryReaders const&) const = default;
};
struct GeometryRow {
    std::uint64_t   placement, section;
    GeometryReaders readers;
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
    std::uint64_t                                              next_ = 1;

public:
    [[nodiscard]] std::span<GeometryRow const> rows() const { return rows_; }
    [[nodiscard]] static GeometryReaders readers(scene::EvaluatedStaticMeshSection const& row) {
        return {!row.shadow_only, row.casts_shadows, !row.camera_only};
    }

    [[nodiscard]] GeometryRecords stage(std::span<scene::EvaluatedStaticMeshSection const> publication) const {
        GeometryRecords result;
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
                {handle(placement, placements_, result.placements_), handle(section, sections_, result.sections_), readers(row)});
        }
        return result;
    }
};
} // namespace tajs::renderer
