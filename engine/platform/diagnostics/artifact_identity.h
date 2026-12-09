#pragma once

#include "engine/core/diagnostics/session.h"

#include <filesystem>
#include <string>

namespace tajs::platform::diagnostics {
std::string file_sha256(std::filesystem::path const& path);
// Worker-only. Inputs are explicit metadata paths: executable_path,
// shader_directory, project_directory. Missing paths remain unavailable.
// Files changing during hashing invalidate that identity instead of producing
// a false exact-workload claim. Files changed earlier in a capture need a separate
// scene revision; this function cannot reconstruct historical asset bytes.
void enrich_manifest(tajs::diagnostics::CaptureManifest& manifest);
} // namespace tajs::platform::diagnostics
