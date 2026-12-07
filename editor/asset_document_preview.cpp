#include "editor/asset_document_preview.h"

#include "editor/scene_tools.h"

#include <algorithm>
#include <cmath>

namespace tajs::editor {
using namespace DirectX;

void AssetDocumentPreview::prepare(assets::AssetId asset, std::shared_ptr<assets::AssetDatabase const> database, unsigned width,
                                   unsigned height, std::unordered_set<scene::EntityId> const* hidden) {
    bool const changed_visibility = hidden ? *hidden != hidden_ : !hidden_.empty();
    if (changed_visibility) {
        if (hidden) {
            hidden_ = *hidden;
        } else {
            hidden_.clear();
        }
    }
    auto const changed =
        changed_visibility || asset != asset_ || (database_ != database && std::ranges::any_of(dependencies_, [&](auto const dependency) {
                                                      auto const* old = database_->find(dependency);
                                                      auto const* next = database->find(dependency);
                                                      return !old || !next || !old->shares_payload(*next);
                                                  }));
    if (changed) {
        asset_ = asset;
        ++requested_;
        diagnostic_.clear();
        dependencies_ = asset_preview_dependencies(*database, asset);
    }
    database_ = std::move(database);
    try {
        if (pending_.valid() && pending_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                auto source = pending_.get();
                if (running_ == requested_) {
                    publish(std::move(source));
                }
            } catch (...) {
                if (running_ == requested_) {
                    throw;
                }
            }
        }
        if (!pending_.valid() && running_ != requested_) {
            running_ = requested_;
            pending_ = std::async(std::launch::async, [database = database_, asset, hidden = hidden_] {
                return build_asset_preview(*database, asset, 2048U, false, hidden);
            });
        }
        if (renderer_ && interactive_ && width != 0 && height != 0) {
            auto const size = ui::Size{static_cast<float>(width), static_cast<float>(height)};
            if (size != image_extent_) {
                renderer_->resize(width, height);
                image_extent_ = size;
                dirty_ = true;
                has_frame_ = false;
            }
        }
    } catch (std::exception const& error) {
        diagnostic_ = error.what();
        dirty_ = false;
    }
}

void AssetDocumentPreview::publish(AssetPreviewSource source) {
    auto& device = resources_->device();
    if (auto* pixels = std::get_if<platform::RgbaImage>(&source)) {
        graphics::SampledTextureUpload const upload{.image = *pixels, .name = L"Asset document image", .generate_mips = false};
        auto                                 textures = graphics::upload_sampled_textures(device, std::span(&upload, 1U));
        ID3D12Resource*                      previous = image_.resource.Get();
        device.defer_release(std::span(&previous, 1U));
        image_ = std::move(textures.front());
        image_extent_ = {static_cast<float>(pixels->width), static_cast<float>(pixels->height)};
        interactive_ = false;
        dirty_ = false;
        has_frame_ = true;
        return;
    }
    auto world = std::get<scene::RenderWorldSnapshot>(std::move(source));
    if (!renderer_) {
        renderer_ = std::make_unique<renderer::Renderer>(device, assets_, resources_);
    }
    auto const center = XMLoadFloat3(&world.bounds.min) * .5F + XMLoadFloat3(&world.bounds.max) * .5F;
    XMStoreFloat3(&center_, center);
    fitted_ = world.camera;
    distance_ = XMVectorGetX(XMVector3Length(center - XMLoadFloat3(&fitted_.position)));
    static_cast<void>(renderer_->set_world(std::move(world), false));
    if (!interactive_) {
        image_extent_ = {};
        has_frame_ = false;
    }
    interactive_ = true;
    dirty_ = true;
}

scene::Camera AssetDocumentPreview::camera() const {
    auto result = fitted_;
    result.turn(yaw_, pitch_);
    XMStoreFloat3(&result.position, XMLoadFloat3(&center_) - result.forward() * (distance_ / zoom_));
    result.near_distance_m = fitted_.near_distance_m / std::max(zoom_, 1.F);
    result.far_distance_m = fitted_.far_distance_m / std::min(zoom_, 1.F);
    return result;
}

void AssetDocumentPreview::orbit(float dx, float dy) {
    yaw_ = std::remainder(yaw_ + dx * .009F, XM_2PI);
    pitch_ = std::clamp(pitch_ + dy * .009F, -1.48F - fitted_.pitch, 1.48F - fitted_.pitch);
    dirty_ = true;
}

bool AssetDocumentPreview::frame() {
    yaw_ = pitch_ = 0.F;
    zoom_ = 1.F;
    pan_ = {};
    dirty_ = interactive_;
    return true;
}

bool AssetDocumentPreview::input(ui::InputEvent const& event) {
    if (event.type == ui::InputType::KeyDown && event.key == 'F') {
        return frame();
    }
    if (event.type == ui::InputType::Wheel) {
        zoom_ = std::clamp(zoom_ * std::exp2(event.wheel * .20F), .35F, interactive_ ? 2.5F : 6.F);
        dirty_ = interactive_;
    } else if (event.type == ui::InputType::PointerMove) {
        if (interactive_) {
            orbit(event.position.x, event.position.y);
        } else {
            pan_.x = std::clamp(pan_.x + event.position.x, -2048.F, 2048.F);
            pan_.y = std::clamp(pan_.y + event.position.y, -2048.F, 2048.F);
        }
    } else {
        return false;
    }
    return true;
}

LiveAssetPreview AssetDocumentPreview::state() const {
    return {.status = {!diagnostic_.empty() ? AssetPreviewState::Unavailable
                       : has_frame_         ? AssetPreviewState::Ready
                                            : AssetPreviewState::Loading,
                       diagnostic_},
            .image_extent = image_extent_,
            .pan = pan_,
            .zoom = interactive_ ? 1.F : zoom_,
            .viewport = interactive_};
}

void AssetDocumentPreview::record(std::vector<ui::ImageBinding>& images) {
    if (interactive_ && renderer_ && image_extent_.width > 0.F && image_extent_.height > 0.F) {
        if (dirty_) {
            renderer_->record(camera(), {.ambient_occlusion = false, .gpu_frustum_culling = false});
            dirty_ = false;
            has_frame_ = true;
        }
        if (auto const preview = renderer_->preview_texture(); preview.resource != nullptr) {
            images.push_back(
                {.id = Workspace::asset_document_texture, .resource = preview.resource, .format = renderer::PreviewTexture::format});
        }
    } else if (image_.resource) {
        images.push_back({.id = Workspace::asset_document_texture, .resource = image_.resource.Get(), .format = image_.srv_format});
    }
}
} // namespace tajs::editor
