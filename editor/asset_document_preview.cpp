#include "engine/core/diagnostics/diagnostics.h"

#include "editor/asset_document_preview.h"

#include "editor/scene_tools.h"
#include "engine/assets/texture_product.h"
#include "engine/renderer/materials/texture_product_upload.h"
#include "engine/scene/document_validation.h"
#include "engine/scene/composition.h"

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
    TAJS_PROFILE_SCOPE_CATEGORY("Asset preview retirement", diagnostics::Category::Startup);
    if (pending_.valid()) {
        if (pending_.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        pending_ = {};
    }
    release_image();
    renderer_.reset();
    world_ = {};
    graph_ = {};
    animation_.reset();
    animation_pending_ = false;
    drag_revision_ = 0;
    staged_graph_.reset();
    overlay_.clear();
    database_.reset();
    dependencies_.clear();
    asset_ = {};
    image_extent_ = {};
    has_frame_ = interactive_ = dirty_ = overlay_dirty_ = false;
    diagnostic_.clear();
}

void AssetDocumentPreview::prepare(assets::AssetId asset, std::shared_ptr<assets::AssetDatabase const> database, unsigned width,
                                   unsigned height, std::unordered_set<scene::EntityId> const* hidden, scene::EntityId selected,
                                   scene::DescriptorBinding const descriptor_binding) {
    TAJS_PROFILE_SCOPE_CATEGORY("Asset preview preparation", diagnostics::Category::Asset);
    if (selected_ != selected) {
        selected_ = selected;
        overlay_dirty_ = interactive_;
    }
    bool const changed_visibility = hidden ? *hidden != hidden_ : !hidden_.empty();
    if (changed_visibility) {
        if (hidden) {
            hidden_ = *hidden;
        } else {
            hidden_.clear();
        }
    }
    auto const changed = descriptor_binding != descriptor_binding_ || changed_visibility || asset != asset_ ||
                         (database_ != database && std::ranges::any_of(dependencies_, [&](auto const dependency) {
                              return preview_input_changed(database_->find(dependency), database->find(dependency));
                          }));
    if (changed) {
        if (renderer_) {
            renderer_->retry_pipelines();
        }
        if (asset != asset_) {
            animation_.reset();
            animation_pending_ = false;
        }
        asset_ = asset;
        ++requested_;
        diagnostic_.clear();
        dependencies_ = asset_preview_dependencies(*database, asset);
    }
    database_ = std::move(database);
    descriptor_binding_ = descriptor_binding;
    try {
        if (renderer_ && staged_graph_ && renderer_->descriptor_binding() != descriptor_binding_) {
            auto replacement = std::make_unique<renderer::Renderer>(resources_->device(), assets_, resources_, descriptor_binding_);
            static_cast<void>(replacement->set_world(world_, false));
            renderer_ = std::move(replacement);
            image_extent_ = {};
            submission_ = 0U;
            has_frame_ = false;
            dirty_ = true;
            diagnostic_.clear();
        }
        if (pending_.valid() && pending_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                auto source = pending_.get();
                if (running_ == requested_ && !staged_graph_) {
                    publish(std::move(source));
                }
            } catch (...) {
                if (running_ == requested_) {
                    throw;
                }
            }
        }
        if (!staged_graph_ && !pending_.valid() && running_ != requested_) {
            running_ = requested_;
            pending_ = std::async(std::launch::async, [database = database_, asset, hidden = hidden_] {
                return build_asset_preview(*database, asset, 2048U, false, hidden);
            });
        }
        if (renderer_ && renderer_->descriptor_binding() == descriptor_binding_ && interactive_ && width != 0 && height != 0) {
            auto const size = ui::Size{static_cast<float>(width), static_cast<float>(height)};
            if (size != image_extent_) {
                renderer_->resize(width, height);
                image_extent_ = size;
                dirty_ = true;
                has_frame_ = false;
            }
            renderer::FrameOptions const options{
                .ambient_occlusion = false, .gpu_frustum_culling = false, .descriptor_binding = descriptor_binding_};
            renderer_->prepare(camera(), options);
            auto const pipelines = renderer_->poll_pipelines(camera(), options);
            pipelines_ready_ = pipelines.state == renderer::PipelinePreparation::State::Ready;
            if (pipelines.state == renderer::PipelinePreparation::State::Failed) {
                throw std::runtime_error(std::string(pipelines.detail));
            }
        }
    } catch (std::exception const& error) {
        diagnostic_ = error.what();
        dirty_ = false;
    }
}

void AssetDocumentPreview::publish(AssetPreviewSource source) {
    TAJS_PROFILE_SCOPE_CATEGORY("Asset preview publication", diagnostics::Category::Asset);
    auto& device = resources_->device();
    drag_revision_ = 0;
    if (auto* pixels = std::get_if<platform::RgbaImage>(&source)) {
        auto const      product = assets::build_texture_product(*pixels, {.generate_mips = false});
        auto const      upload = renderer::texture_product_upload(product, L"Asset document image");
        auto            textures = graphics::upload_sampled_textures(device, std::span(&upload, 1U));
        ID3D12Resource* previous = image_.resource.Get();
        device.defer_release(std::span(&previous, 1U));
        image_ = std::move(textures.front());
        image_extent_ = {static_cast<float>(pixels->width), static_cast<float>(pixels->height)};
        interactive_ = false;
        animation_.reset();
        animation_pending_ = false;
        dirty_ = false;
        has_frame_ = true;
        return;
    }
    auto                                world = std::get<scene::RenderWorldSnapshot>(std::move(source));
    std::unique_ptr<renderer::Renderer> replacement;
    if (!renderer_ || renderer_->descriptor_binding() != descriptor_binding_) {
        replacement = std::make_unique<renderer::Renderer>(device, assets_, resources_, descriptor_binding_);
    }
    auto*       target = replacement ? replacement.get() : renderer_.get();
    auto const  center = XMLoadFloat3(&world.bounds.min) * .5F + XMLoadFloat3(&world.bounds.max) * .5F;
    auto const  fitted = world.camera;
    auto const* record = database_->find(asset_);
    if (record && record->kind() == assets::AssetKind::Composition) {
        auto graph = scene::resolve_compositions(record->get<assets::CompositionAsset>()->graph, *database_).graph;
        world = build_composition_preview(graph, *database_, hidden_, &animation_);
        static_cast<void>(target->set_world(world, false));
        world_ = std::move(world);
        graph_ = std::move(graph);
    } else {
        animation_.reset();
        animation_pending_ = false;
        static_cast<void>(target->set_world(world, false));
        world_ = std::move(world);
    }
    if (replacement) {
        renderer_ = std::move(replacement);
        image_extent_ = {};
        submission_ = 0U;
        has_frame_ = false;
    }
    diagnostic_.clear();
    XMStoreFloat3(&latest_center_, center);
    latest_fit_ = fitted;
    if (!interactive_) {
        center_ = latest_center_;
        fitted_ = latest_fit_;
        distance_ = XMVectorGetX(XMVector3Length(center - XMLoadFloat3(&fitted_.position)));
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

bool AssetDocumentPreview::frame(scene::EntityId entity) {
    center_ = latest_center_;
    fitted_ = latest_fit_;
    distance_ = XMVectorGetX(XMVector3Length(XMLoadFloat3(&center_) - XMLoadFloat3(&fitted_.position)));
    if (entity) {
        auto const selected = graph_.index(entity);
        if (selected) {
            auto const bounds = entity_bounds(world_, graph_, scene::EntityTransforms(graph_), *selected);
            auto const min = XMLoadFloat3(&bounds.min);
            auto const max = XMLoadFloat3(&bounds.max);
            auto const center = min * .5F + max * .5F;
            auto const radius = std::max(.15F, XMVectorGetX(XMVector3Length(max * .5F - min * .5F)));
            XMStoreFloat3(&center_, center);
            fitted_.near_distance_m = radius * .05F;
            fitted_.far_distance_m = radius * 12.F;
            distance_ = radius * 3.F;
        }
    }
    yaw_ = pitch_ = 0.F;
    zoom_ = 1.F;
    pan_ = {};
    dirty_ = interactive_;
    return true;
}

void AssetDocumentPreview::set_overlay(std::span<renderer::OverlayTriangle const> overlay) {
    auto const equal = [](renderer::OverlayTriangle const& a, renderer::OverlayTriangle const& b) {
        if (a.rgba != b.rgba) {
            return false;
        }
        for (std::size_t i = 0; i < a.corners.size(); ++i) {
            if (a.corners[i].x != b.corners[i].x || a.corners[i].y != b.corners[i].y) {
                return false;
            }
        }
        return true;
    };
    if (!std::ranges::equal(overlay_, overlay, equal)) {
        overlay_.assign(overlay.begin(), overlay.end());
        overlay_dirty_ = interactive_;
    }
}

void AssetDocumentPreview::stage_composition(scene::LevelDocument const& resolved) {
    if (!renderer_ || !database_ || !interactive_) {
        return;
    }
    auto world = build_composition_preview(resolved, *database_, hidden_, &animation_);
    auto graph = static_cast<scene::EntityWorld const&>(resolved);
    static_cast<void>(renderer_->set_world(world, false));
    drag_revision_ = 0;
    world_ = std::move(world);
    graph_ = graph;
    staged_graph_ = std::move(graph);
    ++requested_;
    dirty_ = true;
}

void AssetDocumentPreview::clear_stage(bool committed) {
    if (!staged_graph_) {
        return;
    }
    if (!committed && renderer_ && database_) {
        auto const* record = database_->find(asset_);
        auto const* source = record ? record->get<assets::CompositionAsset>() : nullptr;
        if (source) {
            auto world = build_composition_preview(source->graph, *database_, hidden_, &animation_);
            auto graph = scene::resolve_compositions(source->graph, *database_).graph;
            static_cast<void>(renderer_->set_world(world, false));
            world_ = std::move(world);
            graph_ = std::move(graph);
        }
    }
    staged_graph_.reset();
    ++requested_;
    dirty_ = true;
}

void AssetDocumentPreview::set_drag_world(scene::RenderWorldSnapshot const* preview, std::uint64_t revision) {
    if (!renderer_ || !interactive_ || staged_graph_ || drag_revision_ == revision) {
        return;
    }
    renderer_->set_world(preview ? *preview : world_, false);
    drag_revision_ = revision;
    dirty_ = true;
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

void AssetDocumentPreview::tick_animation(float elapsed) {
    if (!renderer_ || !database_ || graph_.empty() || staged_graph_ || drag_revision_ || !diagnostic_.empty() || pending_.valid()) {
        return;
    }
    try {
        animation_pending_ |= animation_.advance(elapsed);
        if (animation_pending_ && resources_->device().submission_complete(submission_)) {
            auto world = build_composition_preview(graph_, *database_, hidden_, &animation_);
            world.camera = camera();
            renderer_->set_world(world, false);
            world_ = std::move(world);
            animation_pending_ = false;
            dirty_ = true;
        }
    } catch (std::exception const& error) {
        diagnostic_ = error.what();
        animation_pending_ = false;
    }
}

void AssetDocumentPreview::animation_play(scene::EntityId player, bool playing) {
    animation_.play(player, playing);
    animation_pending_ = true;
}

void AssetDocumentPreview::animation_seek(scene::EntityId player, float seconds) {
    animation_.seek(player, seconds);
    animation_pending_ = true;
    if (renderer_) {
        renderer_->reset_surface_history();
    }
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
    TAJS_PROFILE_SCOPE_CATEGORY("Asset preview record", diagnostics::Category::Render);
    if (interactive_ && renderer_ && image_extent_.width > 0.F && image_extent_.height > 0.F) {
        if (pipelines_ready_ && (dirty_ || overlay_dirty_) && renderer_->descriptor_binding() == descriptor_binding_) {
            std::optional<scene::Bounds> selection;
            if (selected_ && diagnostic_.empty()) {
                if (!graph_.empty()) {
                    auto const& graph = graph_;
                    auto const  entity = graph.index(selected_);
                    if (entity) {
                        auto const index = *entity;
                        auto const visibility = hidden_graph_entities(graph, hidden_);
                        if (visibility.empty() || !visibility[index]) {
                            selection = entity_bounds(world_, graph, scene::EntityTransforms(graph), index);
                        }
                    }
                }
            }
            if (dirty_) {
                renderer_->record(camera(),
                                  {.ambient_occlusion = false, .gpu_frustum_culling = false, .descriptor_binding = descriptor_binding_},
                                  selection ? &*selection : nullptr, overlay_);
            } else {
                renderer_->record_preview_overlay(selection ? &*selection : nullptr, overlay_);
            }
            dirty_ = false;
            overlay_dirty_ = false;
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
