#pragma once

#include "tools/capture/experiment.h"
#include "engine/core/document_json.h"

#include <functional>
#include <string>

namespace tajs::capture::storage {
using document_json::Json;

void publish_directory(std::filesystem::path destination, std::function<void(std::filesystem::path const&)> const& write);
void write_json(std::filesystem::path const& path, Json const& value);
Json read_json(std::filesystem::path const& path);
std::string output_key(renderer::Output output);
std::string shadow_key(renderer::Technique shadows);
std::string primary_key(scene::PrimaryVisibility primary);
Json definition_record(Experiment const& experiment);

void compare_observations(std::filesystem::path const& directory, Json& run);
} // namespace tajs::capture::storage
