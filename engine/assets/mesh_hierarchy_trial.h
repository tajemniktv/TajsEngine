#pragma once

#include "engine/assets/mesh_detail.h"

namespace tajs::assets {
// Offline comparison only. The production selector still consumes VirtualGeometry.
enum class DetailHierarchyTrial { AdjacencyForest, GroupDag };

struct DetailReplacement {
    std::vector<unsigned> finer, coarser;
    float                 error_m = 0.F;
};

struct DetailHierarchyCandidate {
    VirtualGeometry                geometry;
    std::vector<DetailReplacement> replacements;
};

// Both trials start with the actual production forest's exact leaves. Bounds
// and the replacement's error cover the entire input surface of the group.
DetailHierarchyCandidate cook_detail_hierarchy_trial(VirtualGeometry const& baseline, DetailHierarchyTrial topology);
} // namespace tajs::assets
