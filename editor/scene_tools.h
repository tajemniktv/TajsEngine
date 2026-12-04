#pragma once

#include "engine/renderer/geometry/scene.h"

#include <optional>

namespace tajs::editor {

int pick_object(const renderer::SceneDocument &document, const renderer::Camera &camera,
                float x, float y, float width, float height);
std::optional<DirectX::XMFLOAT3> ground_point(const renderer::Camera &camera, float x, float y,
                                             float width, float height, float elevation);
void save_scene_file(const std::filesystem::path &path, const renderer::SceneDocument &document);
std::wstring wide(std::string_view text);
std::string utf8(std::wstring_view text);

} // namespace tajs::editor
