#include "engine/core/tasks.h"
#include "engine/core/diagnostics/diagnostics.h"

#include "editor/asset_document_preview.h"
#include "editor/transform_gizmo.h"
#include "engine/assets/collision.h"

#include "engine/assets/texture_product.h"
#include "engine/renderer/materials/texture_product_upload.h"

#include <algorithm>
#include <cmath>

namespace tajs::editor {
using namespace DirectX;
namespace {
bool preview_input_changed(assets::AssetRecord const* before, assets::AssetRecord const* after) {
    return !before || !after || !before->shares_payload(*after);
}
}

AssetDocumentPreview::~AssetDocumentPreview() {
    publication_.abandon();
    release_image();
}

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
    publication_.abandon();
    release_image();
    renderer_.reset();
    drag_world_.reset();
    world_ = {};
    drag_revision_ = 0;
    database_.reset();
    prepare_collision(false, false);
    dependencies_.clear();
    asset_ = {};
    image_extent_ = {};
    displayed_ = displayed_frame_ = 0;
    interactive_ = dirty_ = false;
    diagnostic_.clear();
}

void AssetDocumentPreview::prepare(assets::AssetId asset, std::shared_ptr<assets::AssetDatabase const> database, unsigned width,
                                   unsigned height, bool show_collision, bool regenerate_collision, MaterialPreview preview) {
    TAJS_PROFILE_SCOPE_CATEGORY("Asset preview preparation", diagnostics::Category::Asset);
    auto const changed = preview != preview_ || asset != asset_ ||
                         (database_ != database && std::ranges::any_of(dependencies_, [&](auto const dependency) {
                              return preview_input_changed(database_->find(dependency), database->find(dependency));
                          }));
    if (changed) {
        prepare_collision(false, false);
        drag_world_.reset();
        if (renderer_) {
            renderer_->retry_pipelines();
        }
        refit_ = refit_ || preview.mesh != preview_.mesh || asset != asset_;
        preview_ = preview;
        asset_ = asset;
        ++requested_;
        diagnostic_.clear();
        dependencies_ = asset_preview_dependencies(*database, asset);
        if (preview.mesh)
            dependencies_.push_back(preview.mesh);
        publication_.queue(requested_);
    }
    database_ = std::move(database);
    try {
        if (pending_.valid() && pending_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            try {
                auto source = pending_.get();
                if (running_ == requested_) {
                    publish(std::move(source));
                    publication_.finish(running_, true);
                }
            } catch (...) {
                if (running_ == requested_) {
                    publication_.finish(running_, false);
                    throw;
                }
            }
        }
        if (!pending_.valid() && running_ != requested_) {
            running_ = requested_;
            pending_ = core::async(core::Priority::Interactive, [database = database_, asset, preview] {
                return build_asset_preview(*database, asset, 2048U, false, preview);
            });
        }
        if (renderer_ && interactive_ && diagnostic_.empty() && publication_.active().source_revision == requested_ && width != 0 &&
            height != 0) {
            if (drag_world_) {
                renderer_->set_world(std::move(*drag_world_), false);
                drag_world_.reset();
            }
            auto const size = ui::Size{static_cast<float>(width), static_cast<float>(height)};
            if (size != image_extent_) {
                renderer_->resize(width, height);
                image_extent_ = size;
                dirty_ = true;
                displayed_ = displayed_frame_ = 0;
            }
            renderer::FrameOptions const options{.ambient_occlusion = false, .gpu_frustum_culling = false};
            renderer_->prepare(camera(), options);
            auto const pipelines = renderer_->poll_pipelines(camera(), options);
            pipelines_ready_ = pipelines.state == renderer::PipelinePreparation::State::Ready;
            if (pipelines.state == renderer::PipelinePreparation::State::Failed) {
                throw std::runtime_error(std::string(pipelines.detail));
            }
        }
    } catch (std::exception const& error) {
        if (!pending_.valid()) {
            publication_.finish(running_, false);
        }
        diagnostic_ = error.what();
        dirty_ = false;
    }
    prepare_collision(show_collision, regenerate_collision);
}

void AssetDocumentPreview::prepare_collision(bool visible, bool regenerate) {
    if (!visible || regenerate) {
        if (collision_) {
            dirty_ = true;
        }
        collision_.reset();
        pending_collision_ = {};
        collision_status_.clear();
        regenerate_collision_ = regenerate;
    }
    // Publication of the matching visual preview establishes that its asset
    // payload is resident. Never trigger a lazy file read on this thread.
    if (!visible || pending_.valid() || !diagnostic_.empty() || !interactive_) {
        return;
    }
    try {
        if (collision_status_.empty()) {
            auto const* record = database_->find(asset_);
            auto const* mesh = record ? record->get<assets::StaticMeshAsset>() : nullptr;
            if (!mesh || mesh->collision == assets::SharedCollision::None) {
                return;
            }
            pending_collision_ = assets::request_collision(*mesh, std::exchange(regenerate_collision_, false));
            collision_status_ = "Cooking…";
        }
        if (pending_collision_.valid() && pending_collision_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
            collision_ = pending_collision_.get();
            pending_collision_ = {};
            std::size_t count = 0;
            if (collision_) {
                for (auto const& part : collision_->geometry.triangles) {
                    if (part.mesh) {
                        count += part.mesh->indices.size() / 3;
                    }
                }
            }
            collision_status_ = std::to_string(count) + (count > collision_preview_triangle_limit ? " triangles (sampled)" : " triangles");
            dirty_ = true;
        }
    } catch (std::exception const& error) {
        pending_collision_ = {};
        collision_status_ = error.what();
    }
}

void AssetDocumentPreview::publish(AssetPreviewSource source) {
    TAJS_PROFILE_SCOPE_CATEGORY("Asset preview publication", diagnostics::Category::Asset);
    auto& device = resources_->device();
    drag_revision_ = 0;
    drag_world_.reset();
    if (auto* pixels = std::get_if<platform::RgbaImage>(&source)) {
        auto const product = assets::build_texture_product(*pixels, {.generate_mips = false});
        auto const upload = renderer::texture_product_upload(product, L"Asset document image", graphics::MemorySubsystem::UserInterface);
        auto       textures = graphics::upload_sampled_textures(device, std::span(&upload, 1U));
        ID3D12Resource* previous = image_.resource.Get();
        device.defer_release(std::span(&previous, 1U));
        image_ = std::move(textures.front());
        image_extent_ = {static_cast<float>(pixels->width), static_cast<float>(pixels->height)};
        interactive_ = false;
        dirty_ = false;
        displayed_ = running_;
        return;
    }
    auto                                world = std::get<scene::RenderWorldSnapshot>(std::move(source));
    std::shared_ptr<renderer::Renderer> replacement;
    if (!renderer_) {
        replacement = std::make_shared<renderer::Renderer>(device, assets_, resources_, renderer::RendererLifetime::SubmissionOwned);
    }
    auto*      target = replacement ? replacement.get() : renderer_.get();
    auto const center = XMLoadFloat3(&world.bounds.min) * .5F + XMLoadFloat3(&world.bounds.max) * .5F;
    auto const fitted = world.camera;
    static_cast<void>(target->set_world(world, false));
    world_ = std::move(world);
    if (replacement) {
        renderer_ = std::move(replacement);
        image_extent_ = {};
        displayed_ = displayed_frame_ = 0;
    }
    diagnostic_.clear();
    XMStoreFloat3(&latest_center_, center);
    latest_fit_ = fitted;
    if (!interactive_ || refit_) {
        frame();
        refit_ = false;
    }
    if (!interactive_) {
        image_extent_ = {};
        displayed_ = displayed_frame_ = 0;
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
    center_ = latest_center_;
    fitted_ = latest_fit_;
    distance_ = XMVectorGetX(XMVector3Length(XMLoadFloat3(&center_) - XMLoadFloat3(&fitted_.position)));
    yaw_ = pitch_ = 0.F;
    zoom_ = 1.F;
    pan_ = {};
    dirty_ = interactive_;
    return true;
}

void AssetDocumentPreview::set_drag_world(scene::RenderWorldSnapshot const* preview, std::uint64_t revision) {
    if (!renderer_ || !interactive_ || drag_revision_ == revision) {
        return;
    }
    drag_world_ = preview ? *preview : world_;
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

LiveAssetPreview AssetDocumentPreview::state() const {
    auto const current = displayed_ == requested_ && diagnostic_.empty();
    auto const status = displayed_ != 0       ? (current ? AssetPreviewState::Ready : AssetPreviewState::Stale)
                        : diagnostic_.empty() ? AssetPreviewState::Loading
                                              : AssetPreviewState::Unavailable;
    return {.status = {status, diagnostic_},
            .displayed_revision = displayed_,
            .image_extent = image_extent_,
            .pan = pan_,
            .zoom = interactive_ ? 1.F : zoom_,
            .viewport = interactive_,
            .collision_pending = pending_collision_.valid() || regenerate_collision_,
            .collision_status = collision_status_};
}

AssetDocumentPreview::Recording AssetDocumentPreview::snapshot() {
    if (interactive_ && renderer_ && image_extent_.width > 0.F && image_extent_.height > 0.F) {
        auto const fresh = pipelines_ready_ && dirty_ && diagnostic_.empty() && publication_.active().source_revision == requested_;
        if (fresh) {
            recording_ = FrameRecording::Requested;
            dirty_ = false;
        }
        return [this, gpu = renderer_, pose = camera(), collision = collision_, extent = image_extent_,
                fresh](std::vector<ui::ImageBinding>& images) {
            TAJS_PROFILE_SCOPE_CATEGORY("Asset preview record", diagnostics::Category::Render);
            // A settled preview is still sampled by composition. Retain it until
            // that submission retires so closing a tab never drains the GPU.
            resources_->device().retain_recording_owner(gpu);
            if (fresh) {
                std::vector<renderer::OverlayTriangle> overlay;
                if (collision) {
                    draw_collision(collision->geometry, pose, {extent.width, extent.height}, overlay);
                }
                gpu->record(pose, {.ambient_occlusion = false, .gpu_frustum_culling = false}, nullptr, overlay);
                recording_ = FrameRecording::Recorded;
            }
            if (auto const preview = gpu->preview_texture(); preview.resource) {
                images.push_back(
                    {.id = Workspace::asset_document_texture, .resource = preview.resource, .format = renderer::PreviewTexture::format});
            }
        };
    }
    return [image = image_](std::vector<ui::ImageBinding>& images) {
        if (image.resource)
            images.push_back({.id = Workspace::asset_document_texture, .resource = image.resource.Get(), .format = image.srv_format});
    };
}

void AssetDocumentPreview::recording_submitted() {
    if (recording_ == FrameRecording::Recorded) {
        recording_ = FrameRecording::Submitted;
    }
}

void AssetDocumentPreview::accept_recording() {
    auto const recording = std::exchange(recording_, FrameRecording::Idle);
    if (recording == FrameRecording::Submitted) {
        displayed_ = publication_.active().source_revision;
        displayed_frame_ = renderer_->last_recorded_frame_id();
    } else if (recording != FrameRecording::Idle) {
        dirty_ = true;
    }
}

std::uint64_t AssetDocumentPreview::scene_image_id() const {
    if (recording_ == FrameRecording::Recorded || recording_ == FrameRecording::Submitted) {
        return renderer_->last_recorded_frame_id();
    }
    return displayed_frame_;
}
} // namespace tajs::editor
