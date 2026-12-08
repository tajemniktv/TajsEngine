#pragma once

#include "engine/assets/animation_asset.h"

#include "thirdparty/nlohmann/json.hpp"

namespace tajs::assets {
nlohmann::json encode_animation_asset(AnimationSetAsset const& animation);
AnimationSetAsset decode_animation_asset(nlohmann::json const& value);
} // namespace tajs::assets
