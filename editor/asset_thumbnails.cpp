#include "editor/asset_thumbnails.h"
#include "editor/workspace.h"
#include "engine/assets/gltf.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace tajs::editor {
namespace {
using namespace DirectX;
constexpr int extent = 96;
constexpr int pitch = 512;
constexpr std::size_t cache_capacity = 160;

float edge(float x, float y, XMFLOAT3 a, XMFLOAT3 b) {
    return (x - a.x) * (b.y - a.y) - (y - a.y) * (b.x - a.x);
}

std::uint8_t display(float value) {
    value = std::clamp(value, 0.0f, 1.0f);
    const float srgb = value <= 0.0031308f ? 12.92f * value : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
    return static_cast<std::uint8_t>(std::lround(255 * srgb));
}

std::optional<platform::RgbaImage> preview(const std::filesystem::path &source) {
    try {
        const auto asset = assets::load_gltf(source);
        const auto view = XMMatrixLookAtLH(XMVectorSet(1.8f, 1.3f, -2.2f, 0), XMVectorZero(), XMVectorSet(0,1,0,0));
        XMVECTOR minimum = XMVectorReplicate(INFINITY), maximum = XMVectorReplicate(-INFINITY);
        for (const auto &instance : asset.instances) {
            const auto &mesh = asset.meshes[instance.mesh];
            const auto transform = XMLoadFloat4x4(&instance.transform) * view;
            for (unsigned corner = 0; corner < 8; ++corner) {
                const auto point = XMVectorSet(corner & 1 ? mesh->max.x : mesh->min.x,
                                               corner & 2 ? mesh->max.y : mesh->min.y,
                                               corner & 4 ? mesh->max.z : mesh->min.z, 1);
                const auto projected = XMVector3TransformCoord(point, transform);
                minimum = XMVectorMin(minimum, projected);
                maximum = XMVectorMax(maximum, projected);
            }
        }
        const auto range = maximum - minimum;
        const auto span = std::max(XMVectorGetX(range), XMVectorGetY(range));
        if (!std::isfinite(span) || span <= 0.0001f) return std::nullopt;
        const auto center = (maximum + minimum) * 0.5f;
        const auto scale = (extent - 12) / span;
        platform::RgbaImage result{extent, extent, std::vector<std::uint8_t>(extent * extent * 4)};
        std::vector<float> depth(extent * extent, INFINITY);
        std::size_t triangles = 0;
        for (const auto &instance : asset.instances) triangles += asset.meshes[instance.mesh]->indices.size() / 3;
        // Large imports stay bounded and share the same thumbnail view.
        const auto stride = std::max<std::size_t>(1, (triangles + 159'999) / 160'000);
        std::size_t triangle = 0;
        for (const auto &instance : asset.instances) {
            const auto &mesh = *asset.meshes[instance.mesh];
            const auto transform = XMLoadFloat4x4(&instance.transform) * view;
            for (std::size_t t = 0; t + 2 < mesh.indices.size(); t += 3, ++triangle) {
                if (triangle % stride) continue;
                std::array<XMFLOAT3, 3> screen{};
                std::array<XMVECTOR, 3> points;
                for (unsigned i = 0; i < 3; ++i) {
                    points[i] = XMVector3TransformCoord(XMLoadFloat3(&mesh.vertices[mesh.indices[t + i]].position), transform);
                    XMStoreFloat3(&screen[i], (points[i] - center) * scale);
                    screen[i].x += extent * 0.5f;
                    screen[i].y = extent * 0.5f - screen[i].y;
                }
                const auto [a, b, c] = screen;
                const float area = edge(a.x, a.y, b, c);
                if (!std::isfinite(area) || std::abs(area) < 0.00001f) continue;
                const auto left = std::max(0, static_cast<int>(std::floor(std::min({a.x,b.x,c.x}))));
                const auto right = std::min(extent - 1, static_cast<int>(std::ceil(std::max({a.x,b.x,c.x}))));
                const auto top = std::max(0, static_cast<int>(std::floor(std::min({a.y,b.y,c.y}))));
                const auto bottom = std::min(extent - 1, static_cast<int>(std::ceil(std::max({a.y,b.y,c.y}))));
                const auto normal = XMVector3Normalize(XMVector3Cross(points[1]-points[0],points[2]-points[0]));
                const float light = 0.26f + 0.74f * std::abs(XMVectorGetX(XMVector3Dot(normal, XMVectorSet(0.27f,0.69f,-0.67f,0))));
                const auto base = mesh.material.base_color;
                const std::array color{display(base.x * light), display(base.y * light), display(base.z * light), std::uint8_t{255}};
                for (int y = top; y <= bottom; ++y) {
                    for (int x = left; x <= right; ++x) {
                        const float u = edge(x + .5f, y + .5f, b, c) / area;
                        const float v = edge(x + .5f, y + .5f, c, a) / area;
                        const float w = 1 - u - v;
                        if (std::min({u,v,w}) < 0) continue;
                        const float z = u*a.z + v*b.z + w*c.z;
                        const auto pixel = y * extent + x;
                        if (z >= depth[pixel]) continue;
                        depth[pixel] = z;
                        std::ranges::copy(color, result.pixels.begin() + pixel * 4);
                    }
                }
            }
        }
        return result;
    } catch (const std::exception &) {
        return std::nullopt;
    }
}

Microsoft::WRL::ComPtr<ID3D12Resource> upload(graphics::Device &device, ID3D12GraphicsCommandList &list,
                                             const platform::RgbaImage &image) {
    std::vector<std::byte> padded(extent * pitch);
    for (unsigned y = 0; y < extent; ++y) {
        std::memcpy(padded.data() + y * pitch, image.pixels.data() + y * extent * 4, extent * 4);
    }
    auto staging = device.upload(padded);
    auto texture = graphics::create_texture_2d(device.native(), extent, extent, DXGI_FORMAT_R8G8B8A8_UNORM,
                                               D3D12_RESOURCE_FLAG_NONE, D3D12_RESOURCE_STATE_COPY_DEST,
                                               nullptr, L"Asset browser thumbnail");
    D3D12_TEXTURE_COPY_LOCATION input{};
    input.pResource = staging.Get();
    input.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    input.PlacedFootprint.Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, extent, extent, 1, pitch};
    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = texture.Get();
    destination.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    list.CopyTextureRegion(&destination, 0, 0, 0, &input, nullptr);
    graphics::Device::transition(list, *texture.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE);
    ID3D12Resource *keep[]{staging.Get(), texture.Get()};
    device.retain_upload_targets(keep);
    return texture;
}

} // namespace

bool AssetThumbnails::poll() {
    if (!pending_ || pending_->result.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return false;
    auto pixels = pending_->result.get();
    const auto entry = entries_.find(pending_->id);
    if (entry != entries_.end()) entry->second.pixels = std::move(pixels);
    pending_.reset();
    return true;
}

void AssetThumbnails::clear() {
    entries_.clear();
}

void AssetThumbnails::invalidate(const std::filesystem::path &source) {
    std::erase_if(entries_, [&](const auto &entry) { return entry.second.source == source; });
}

void AssetThumbnails::append(graphics::Device &device, ID3D12GraphicsCommandList &list, const ui::DrawList &draw,
                             std::span<const scene::ProjectAsset> assets, std::vector<ui::ImageBinding> &images) {
    ++frame_;
    for (const auto &item : draw.commands()) {
        if (images.size() >= 256) break;
        constexpr auto catalog_mask = 1ull << 63;
        if (item.type != ui::DrawType::Image || !(item.texture & catalog_mask) ||
            std::ranges::find(images, item.texture, &ui::ImageBinding::id) != images.end()) continue;
        const auto catalog_index = item.texture & ~catalog_mask;
        if (catalog_index >= assets.size()) continue;
        const auto &asset = assets[catalog_index];
        const auto id = asset.id;
        auto found = entries_.find(id);
        if (found == entries_.end() && !pending_) {
            found = entries_.try_emplace(id, Entry{asset.source, {}, {}, frame_}).first;
            pending_.emplace(Pending{id, std::async(std::launch::async, preview, asset.source)});
        }
        if (found == entries_.end()) continue;
        auto &entry = found->second;
        entry.used = frame_;
        if (entry.pixels) {
            entry.texture = upload(device, list, *entry.pixels);
            entry.pixels.reset();
        }
        if (entry.texture) images.push_back({item.texture, entry.texture.Get(), DXGI_FORMAT_R8G8B8A8_UNORM});
    }
    if (entries_.size() > cache_capacity) {
        const auto oldest = std::ranges::min_element(entries_, {}, [](const auto &item) { return item.second.used; });
        if (oldest->second.used != frame_ && (!pending_ || oldest->first != pending_->id)) entries_.erase(oldest);
    }
}

} // namespace tajs::editor
