#pragma once

#include <filesystem>
#include <memory>

namespace tajs::platform {
class Window;
}
namespace tajs::renderer {
class RenderResources;
}

namespace tajs::editor {
void inspect_geometry_fixtures(platform::Window& owner, std::filesystem::path const& shaders,
                               std::shared_ptr<renderer::RenderResources> const& resources);
}
