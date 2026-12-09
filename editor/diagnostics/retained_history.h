#pragma once

#include "engine/core/diagnostics/session.h"

namespace tajs::editor {
// Converts a retained snapshot for export without reading live editor state or
// performing I/O. Loss counts cover the recorder lifetime, including overwritten
// history; the selected records are additionally bounded by capture limits.
diagnostics::SessionData retained_history(diagnostics::Snapshot snapshot, diagnostics::CaptureManifest manifest, bool startup);
} // namespace tajs::editor
