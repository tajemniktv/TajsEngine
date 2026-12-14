#pragma once
#include "engine/core/diagnostics/session.h"

namespace tajs::project {
// Resolve executable, shader and saved project identities on a capture worker.
// Capture-time drafts and scene revisions must be reported separately.
void enrich_manifest(tajs::diagnostics::CaptureManifest& manifest);
}
