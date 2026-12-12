#pragma once

#include "engine/assets/material_edit.h"

namespace tajs::assets {
// A single authoring edit. Reads see the resolved pre-edit material and
// the last node produces a normal typed parameter, with no runtime graph.
MaterialValue evaluate_material_graph(SurfaceMaterial const& source, MaterialProperty target, std::string_view text);
} // namespace tajs::assets
