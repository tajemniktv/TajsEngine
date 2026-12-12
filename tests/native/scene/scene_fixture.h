#pragma once

#include "engine/assets/native_asset_codec.h"

namespace tajs::test {
inline std::string scene_bytes(assets::AssetId id, std::string name, scene::SceneDocument document) {
    assets::AssetRecord record{};
    record.id = id;
    record.name = std::move(name);
    record.payload = std::make_shared<assets::AssetPayload const>(assets::SceneAsset{std::move(document)});
    return assets::encode_native_asset(record, {});
}
inline scene::SceneDocument scene_from_bytes(std::string_view bytes) {
    auto record = assets::decode_native_asset(bytes, {});
    return record.get<assets::SceneAsset>()->graph;
}
}
