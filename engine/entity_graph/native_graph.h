#pragma once

#include "engine/entity_graph/entity_graph.h"

namespace tajs::scene {
std::string encode_native_graph(EntityWorld const& graph);
EntityWorld decode_native_graph(std::string_view source);
GraphReferences inspect_native_graph_references(std::string_view source);
} // namespace tajs::scene
