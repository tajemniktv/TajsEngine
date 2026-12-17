#include "editor/viewport_camera.h"
#include "engine/core/document_json.h"
#include "engine/core/log.h"
#include "engine/platform/atomic_file.h"

#include <array>
#include <cmath>
#include <fstream>

namespace tajs::editor {
namespace {
auto pose_path(ViewportCameraStore const& store, assets::AssetId id) {
    return store.root / "viewport-cameras" / assets::asset_id_string(store.project) / (assets::asset_id_string(id) + ".json");
}
using Pose = std::array<float, 6>;
bool valid(Pose const& pose) {
    return std::ranges::all_of(pose, [](float v) { return std::isfinite(v); }) && std::abs(pose[4]) <= DirectX::XM_PIDIV2;
}
} // namespace

bool ViewportCameraStore::restore(assets::AssetId id, scene::Camera& camera) const noexcept {
    if (!project || !id || root.empty())
        return false;
    try {
        std::ifstream input(pose_path(*this, id), std::ios::binary);
        if (!input)
            return false;
        auto const data = document_json::Json::parse(input, nullptr, false);
        if (!data.is_array() || data.size() != Pose{}.size() || !std::ranges::all_of(data, [](auto const& x) { return x.is_number(); }))
            return false;
        auto const pose = data.get<Pose>();
        if (!valid(pose))
            return false;
        camera.position = {pose[0], pose[1], pose[2]};
        camera.yaw = pose[3];
        camera.pitch = pose[4];
        camera.roll = pose[5];
        return true;
    } catch (std::exception const& error) {
        core::log_format(core::LogLevel::Warning, "editor", "Could not read viewport camera: {}", error.what());
        return false;
    }
}

void ViewportCameraStore::save(assets::AssetId id, scene::Camera const& camera) const noexcept {
    if (!project || !id || root.empty())
        return;
    try {
        auto const& p = camera.position;
        Pose const  pose{p.x, p.y, p.z, camera.yaw, camera.pitch, camera.roll};
        if (!valid(pose))
            return;
        auto const path = pose_path(*this, id);
        std::filesystem::create_directories(path.parent_path());
        platform::write_atomic_file(path, [&](std::ostream& out) { out << document_json::Json(pose).dump() << '\n'; });
    } catch (std::exception const& error) {
        core::log_format(core::LogLevel::Warning, "editor", "Could not save viewport camera: {}", error.what());
    }
}
} // namespace tajs::editor
