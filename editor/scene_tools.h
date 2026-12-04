#pragma once

#include "engine/scene/document.h"

#include <optional>
#include <string_view>

namespace tajs::editor {

struct OutlinerEntry {
    std::size_t object;
    unsigned depth;
};

std::vector<OutlinerEntry> scene_outliner(const scene::SceneDocument &document);

scene::EntityId pick_object(const scene::SceneDocument &document, const scene::Camera &camera,
                            float x, float y, float width, float height);
std::optional<DirectX::XMFLOAT3> ground_point(const scene::Camera &camera, float x, float y,
                                            float width, float height, float elevation);
void save_scene_file(const std::filesystem::path &path, const scene::SceneDocument &document);
void save_project_file(const std::filesystem::path &path, const scene::Project &project);
std::wstring wide(std::string_view text);
std::string utf8(std::wstring_view text);

} // namespace tajs::editor
