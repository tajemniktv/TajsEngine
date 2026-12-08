#pragma once

#include "engine/assets/model_source.h"

#include <functional>
#include <memory>

struct ufbx_scene;
struct ufbx_node;

namespace tajs::assets {
// Import-time adapter. ufbx owns the FBX evaluator; native assets own all runtime
// rest transforms, skin weights, blend deltas and baked clip samples afterward.
class FbxAnimationImport {
public:
    FbxAnimationImport(ModelSource& result, ufbx_scene const& scene, std::function<void(std::string)> diagnostic);
    ~FbxAnimationImport();
    FbxAnimationImport(FbxAnimationImport const&) = delete;
    FbxAnimationImport& operator=(FbxAnimationImport const&) = delete;

    void bind_node(ModelNode& destination, ufbx_node const& source);
    void bind_mesh(ModelNode& destination, ufbx_node const& source, bool geometry_child);
    void deformers(MeshAsset& destination, ufbx_node const& source, std::span<std::uint32_t const> control_points);
    void finish();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace tajs::assets
