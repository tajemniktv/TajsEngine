#include "editor/asset_document_preview.h"

#include "editor/scene_tools.h"
#include "engine/assets/texture_product.h"
#include "engine/renderer/materials/texture_product_upload.h"
#include "engine/scene/document_validation.h"

#include <algorithm>
#include <cmath>

namespace tajs::editor {
using namespace DirectX;
namespace {
bool preview_input_changed(assets::AssetRecord const* before, assets::AssetRecord const* after) {
    if (!before || !after) {
        return true;
    }
    if (after->kind() == assets::AssetKind::Composition && before->kind() == assets::AssetKind::Composition) {
        if (before->shares_payload(*after)) {
            return false;
        }
        return !scene::same_render_inputs(before->get<assets::CompositionAsset>()->graph, after->get<assets::CompositionAsset>()->graph);
    }
    return !before->shares_payload(*after);
}
}

AssetDocumentPreview::~AssetDocumentPreview() { release_image(); }

void AssetDocumentPreview::release_image() noexcept {
    if (auto* texture = image_.resource.Get()) {
        auto& device = resources_->device();
        try {
            device.defer_release(std::span(&texture, 1U));
        } catch (...) {
            try {
                device.wait_idle();
            } catch (...) {
                // Device removal can fail the final wait.
            }
        }
    }
    image_ = {};
}

void AssetDocumentPreview::release_inactive_resources() {
    if (pending_.valid()) {
        if (pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        pending_ = {};
    }
    release_image();
    renderer_.reset();
    world_ = {};
    database_.reset();
    dependencies_.clear();
    asset_ = {};
    image_extent_ = {};
    has_frame_ = interactive_ = dirty_ = false;
    diagnostic_.clear();
}

void AssetDocumentPreview::prepare(assets::AssetId asset, std::shared_ptr<assets::AssetDatabase const> database, unsigned width,
                                   unsigned height, std::unordered_set<scene::EntityId> const* hidden, scene::EntityId selected) {
    if (selected_ != selected) {
        selected_ = selected;
        dirty_ = interactive_;
    }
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
                                                      return preview_input_changed(database_->find(dependency), database->find(dependency));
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
        auto const      product = assets::build_texture_product(*pixels, {.generate_mips = false});
        auto const      upload = renderer::texture_product_upload(product, L"Asset document image");
        auto            textures = graphics::upload_sampled_textures(device, std::span(&upload, 1U));
        ID3D12Resource* previous = image_.resource.Get();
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
    auto const  center = XMLoadFloat3(&world.bounds.min) * .5F + XMLoadFloat3(&world.bounds.max) * .5F;
    auto const  fitted = world.camera;
    auto const* record = database_->find(asset_);
    if (record && record->kind() == assets::AssetKind::Composition) {
        static_cast<void>(renderer_->set_world(world, false));
        world_ = std::move(world);
    } else {
        static_cast<void>(renderer_->set_world(std::move(world), false));
    }
    XMStoreFloat3(&center_, center);
    fitted_ = fitted;
    distance_ = XMVectorGetX(XMVector3Length(center - XMLoadFloat3(&fitted_.position)));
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

std::optional<scene::EntityId> AssetDocumentPreview::pick(ui::Point normalized) const {
    if (!has_frame_ || !interactive_ || !diagnostic_.empty() || pending_.valid() || running_ != requested_) {
        return std::nullopt;
    }
    return pick_object(world_, camera(), normalized.x * image_extent_.width, normalized.y * image_extent_.height, image_extent_.width,
                       image_extent_.height);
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
    return {.status = {has_frame_             ? AssetPreviewState::Ready
                       : !diagnostic_.empty() ? AssetPreviewState::Unavailable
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
            std::optional<scene::Bounds> selection;
            if (selected_ && diagnostic_.empty() && !pending_.valid()) {
                auto const* record = database_->find(asset_);
                auto const* composition = record ? record->get<assets::CompositionAsset>() : nullptr;
                if (composition) {
                    auto const& graph = composition->graph;
                    auto const  entity = std::ranges::find(graph.objects, selected_, &scene::EntityRecord::id);
                    if (entity != graph.objects.end()) {
                        auto const index = static_cast<std::size_t>(entity - graph.objects.begin());
                        auto const visibility = hidden_graph_entities(graph, hidden_);
                        if (visibility.empty() || !visibility[index]) {
                            selection = entity_bounds(world_, graph, scene::EntityTransforms(graph), index);
                        }
                    }
                }
            }
            renderer_->record(camera(), {.ambient_occlusion = false, .gpu_frustum_culling = false}, selection ? &*selection : nullptr);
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
