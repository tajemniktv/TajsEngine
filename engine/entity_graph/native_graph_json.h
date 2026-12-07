#pragma once

#include "engine/core/document_json.h"
#include "engine/entity_graph/entity_graph.h"

namespace tajs::scene::native_graph_json {
// JSON boundary shared by the Level and asset codecs.
document_json::Json encode(EntityWorld const& graph);
EntityWorld decode(document_json::Json const& value);
GraphReferences inspect(document_json::Json const& value);
// Canonical entity fields are shared with Composition override capture and application.
document_json::Json encode_entity(EntityRecord const& entity);
EntityRecord decode_entity(document_json::Json const& value);
} // namespace tajs::scene::native_graph_json
