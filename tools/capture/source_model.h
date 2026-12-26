#pragma once

#include "engine/project/native_project.h"
#include "engine/scene/render_world.h"

namespace tajs::capture {
scene::Camera frame_bounds(scene::RenderWorldSnapshot const& world);
scene::OpenedScene open_source_model(std::filesystem::path const& source);
} // namespace tajs::capture
