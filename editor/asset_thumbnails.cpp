#include "editor/asset_thumbnails.h"
#include "engine/scene/evaluated_world.h"
#include "editor/workspace.h"
#include "engine/assets/derived_data.h"
#include "engine/platform/hdr_image.h"
#include "engine/scene/components.h"
#include "engine/scene/material_edit.h"
#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/resources/resource.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <stdexcept>

namespace tajs::editor
    {
    namespace
        {
        using namespace DirectX;
        constexpr int         extent         = 96;
        constexpr int         pitch          = 512;
        constexpr std::size_t cache_capacity = 160;
        constexpr auto        native_begin   = 1ull << 61;
        constexpr auto        native_end     = 1ull << 62;

        struct PreviewMesh
            {
            std::shared_ptr <const assets::MeshAsset> geometry;
            XMFLOAT4X4                                transform;
            XMFLOAT3                                  color;
            };

        float edge(float x, float y, XMFLOAT3 a, XMFLOAT3 b)
            {
            return (x - a . x) * (b . y - a . y) - (y - a . y) * (b . x - a . x);
            }

        std::uint8_t display(float value)
            {
            if (std::isnan(value))
                return 0;
            value            = std::clamp(value, 0.0f, 1.0f);
            const float srgb = value <= 0.0031308f ? 12.92f * value : 1.055f * std::pow(value, 1.0f / 2.4f) - 0.055f;
            return static_cast <std::uint8_t>(std::lround(255.0F * srgb));
            }

        std::optional <platform::RgbaImage> preview_meshes(std::span <const PreviewMesh> meshes)
            {
            const auto view    = XMMatrixLookAtLH(XMVectorSet(1.8f, 1.3f, -2.2f, 0.0F), XMVectorZero(), XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F));
            XMVECTOR   minimum = XMVectorReplicate(INFINITY), maximum = XMVectorReplicate(-INFINITY);
            for (const auto & instance : meshes)
                {
                const auto & mesh      = instance . geometry;
                const auto   transform = XMLoadFloat4x4(&instance . transform) * view;
                for (unsigned corner = 0U; corner < 8U; ++corner)
                    {
                    const auto point = XMVectorSet(
                                                   corner & 1U ? mesh -> max . x : mesh -> min . x,
                                                   corner & 2U ? mesh -> max . y : mesh -> min . y,
                                                   corner & 4U ? mesh -> max . z : mesh -> min . z,
                                                   1.0F
                                                  );
                    const auto projected = XMVector3TransformCoord(point, transform);
                    minimum              = XMVectorMin(minimum, projected);
                    maximum              = XMVectorMax(maximum, projected);
                    }
                }
            const auto range = maximum - minimum;
            const auto span  = std::max(XMVectorGetX(range), XMVectorGetY(range));
            if (!std::isfinite(span) || span <= 0.0001f)
                return std::nullopt;
            const auto          center = (maximum + minimum) * 0.5f;
            const auto          scale  = (extent - 12) / span;
            platform::RgbaImage result{extent, extent, std::vector <std::uint8_t>(extent * extent * 4)};
            std::vector <float> depth(extent * extent, INFINITY);
            std::size_t         triangles = 0ULL;
            for (const auto & instance : meshes)
                triangles += instance . geometry -> indices . size() / 3ULL;
            // Large imports stay bounded and share the same thumbnail view.
            const auto  stride   = std::max <std::size_t>(1, (triangles + 159'999ULL) / 160'000ULL);
            std::size_t triangle = 0ULL;
            for (const auto & instance : meshes)
                {
                const auto & mesh      = *instance . geometry;
                const auto   transform = XMLoadFloat4x4(&instance . transform) * view;
                for (std::size_t t = 0ULL; t + 2ULL < mesh . indices . size(); t += 3ULL, ++triangle)
                    {
                    if (triangle % stride)
                        continue;
                    std::array <XMFLOAT3, 3> screen{};
                    std::array <XMVECTOR, 3> points;
                    for (unsigned i = 0U; i < 3U; ++i)
                        {
                        points[i] = XMVector3TransformCoord(XMLoadFloat3(&mesh . vertices[mesh . indices[t + i]] . position), transform);
                        XMStoreFloat3(&screen[i], (points[i] - center) * scale);
                        screen[i] . x += extent * 0.5f;
                        screen[i] . y = extent * 0.5f - screen[i] . y;
                        }
                    const auto  [a, b, c] = screen;
                    const float area      = edge(a . x, a . y, b, c);
                    if (!std::isfinite(area) || std::abs(area) < 0.00001f)
                        continue;
                    const auto min_x = std::floor(std::min({a . x, b . x, c . x}));
                    const auto max_x = std::ceil(std::max({a . x, b . x, c . x}));
                    const auto min_y = std::floor(std::min({a . y, b . y, c . y}));
                    const auto max_y = std::ceil(std::max({a . y, b . y, c . y}));
                    constexpr auto last_pixel = static_cast <float>(extent - 1);
                    if (max_x < 0 || min_x > last_pixel || max_y < 0 || min_y > last_pixel)
                        continue;
                    const auto left   = static_cast <int>(std::max(0.0f, min_x));
                    const auto right  = static_cast <int>(std::min(last_pixel, max_x));
                    const auto top    = static_cast <int>(std::max(0.0f, min_y));
                    const auto bottom = static_cast <int>(std::min(last_pixel, max_y));
                    const auto normal = XMVector3Normalize(XMVector3Cross(points[1ULL] - points[0ULL], points[2ULL] - points[0ULL]));
                    const float light = 0.26f + 0.74f * std::abs(XMVectorGetX(XMVector3Dot(normal, XMVectorSet(0.27f, 0.69f, -0.67f, 0.0F))));
                    const auto base = instance . color;
                    const std::array color{
                            display(base . x * light),
                            display(base . y * light),
                            display(base . z * light),
                            std::uint8_t{255}
                            };
                    for (int y = top; y <= bottom; ++y)
                        {
                        for (int x = left; x <= right; ++x)
                            {
                            const auto  sample_x = static_cast <float>(x) + .5f;
                            const auto  sample_y = static_cast <float>(y) + .5f;
                            const float u = edge(sample_x, sample_y, b, c) / area;
                            const float v = edge(sample_x, sample_y, c, a) / area;
                            const float w = 1.0F - u - v;
                            if (!(u >= 0 && v >= 0 && w >= 0))
                                continue;
                            const float z     = u * a . z + v * b . z + w * c . z;
                            const auto  pixel = static_cast <std::size_t>(y * extent + x);
                            if (!std::isfinite(z) || z >= depth[pixel])
                                continue;
                            depth[pixel] = z;
                            std::ranges::copy(color, result . pixels . data() + pixel * 4);
                            }
                        }
                    }
                }
            return result;
            }

        platform::RgbaImage square_thumbnail(const platform::RgbaImage & image)
            {
            const auto row_bytes = static_cast <std::size_t>(image . width) * 4;
            if (image . width > extent || image . height > extent || image . pixels . size() != row_bytes * image . height)
                throw std::invalid_argument("Invalid asset thumbnail image dimensions.");
            platform::RgbaImage result{extent, extent, std::vector <std::uint8_t>(extent * extent * 4)};
            const auto          source = std::span(image . pixels);
            const auto          x = (extent - image . width) / 2U;
            const auto          y = (extent - image . height) / 2U;
            for (unsigned row = 0U; row < image . height; ++row)
                {
                auto * destination = result . pixels . data() + ((y + row) * extent + x) * 4;
                static_cast <void>(std::ranges::copy(source . subspan(row * row_bytes, row_bytes), destination));
                }
            return result;
            }

        platform::RgbaImage preview_material(const assets::SurfaceMaterial & material)
            {
            platform::RgbaImage result{extent, extent, std::vector <std::uint8_t>(extent * extent * 4)};
            const auto          light  = XMVector3Normalize(XMVectorSet(-.55f, .65f, .75f, 0.0F));
            const auto          half   = XMVector3Normalize(light + XMVectorSet(0.0F, 0.0F, 1.0F, 0.0F));
            const auto          base   = XMLoadFloat3(&material . base_color);
            const auto          f0     = XMVectorLerp(XMVectorReplicate(.04f * material . specular_factor), base, material . metallic);
            const auto          spread = std::max(.13f, material . roughness);
            for (unsigned y = 0U; y < extent; ++y)
                {
                for (unsigned x = 0U; x < extent; ++x)
                    {
                    constexpr float center = static_cast <float>(extent) * .5F;
                    constexpr float radius = static_cast <float>(extent) * .43F;
                    const auto nx = (static_cast <float>(x) + .5F - center) / radius;
                    const auto ny = (center - static_cast <float>(y) - .5F) / radius;
                    const auto r2 = nx * nx + ny * ny;
                    if (r2 >= 1.0F)
                        continue;
                    const auto normal    = XMVectorSet(nx, ny, std::sqrt(1.0F - r2), 0.0F);
                    const auto lambert   = std::max(0.f, XMVectorGetX(XMVector3Dot(normal, light)));
                    const auto highlight = std::pow(std::max(0.f, XMVectorGetX(XMVector3Dot(normal, half))), 2.0F / (spread * spread));
                    const auto glossy    = (.25f + 1.5f * highlight / (.25f + spread)) * (.5f + .5f * lambert);
                    XMFLOAT3   color;
                    XMStoreFloat3(&color, base * ((.10f + .84f * lambert) * (1.0F - material . metallic)) + f0 * glossy);
                    const auto offset           = (y * extent + x) * 4U;
                    result . pixels[offset]     = display(color . x);
                    result . pixels[offset + 1U] = display(color . y);
                    result . pixels[offset + 2U] = display(color . z);
                    result . pixels[offset + 3U] = 255;
                    }
                }
            return result;
            }

        std::optional <platform::RgbaImage> preview_native(const assets::AssetDatabase & database, assets::AssetId id)
            {
            try
                {
                const auto * record = database . find(id);
                if (!record)
                    return {};
                if (const auto * texture = record -> get <assets::Texture2DAsset>())
                    {
                    return square_thumbnail(assets::decoded_texture(texture -> image -> encoded, extent));
                    }
                if (record -> get <assets::MaterialAsset>() || record -> get <assets::MaterialInstanceAsset>())
                    {
                    return preview_material(database . resolve_authored_material(id) . surface);
                    }
                if (const auto * mesh = record -> get <assets::StaticMeshAsset>())
                    {
                    std::vector <PreviewMesh> inputs;
                    XMFLOAT4X4                identity;
                    XMStoreFloat4x4(&identity, XMMatrixIdentity());
                    for (const auto & primitive : mesh -> primitives)
                        {
                        const auto material = mesh -> slots . at(primitive . slot) . material;
                        const auto surface  = material ?
                                                  database . resolve_authored_material(material) . surface :
                                                  assets::SurfaceMaterial{};
                        inputs . push_back({primitive . mesh, identity, surface . base_color});
                        }
                    return preview_meshes(inputs);
                    }
                if (const auto * composition = record -> get <assets::CompositionAsset>())
                    {
                    scene::LevelDocument document;
                    scene::instantiate_composition(document, *composition, database);
                    const auto                world = scene::evaluate_world(document, database);
                    std::vector <PreviewMesh> meshes;
                    for (const auto & section : world . sections)
                        {
                        meshes . push_back({section . mesh, section . transform, section . material . base_color});
                        }
                    return preview_meshes(meshes);
                    }
                if (const auto * environment = record -> get <assets::EnvironmentTextureAsset>())
                    {
                    const auto hdr = platform::decode_radiance_hdr(environment -> encoded);
                    const auto height = std::max(1u, static_cast <unsigned>((std::min)(1.0, double(hdr . height) / hdr . width) * extent));
                    platform::RgbaImage image{extent, height, std::vector <std::uint8_t>(extent * height * 4U)};
                    for (unsigned y = 0U; y < height; ++y)
                        {
                        for (unsigned x = 0U; x < extent; ++x)
                            {
                            const auto sample = (static_cast <std::size_t>(y * hdr . height / height) * hdr . width + x * hdr . width /
                                                 extent) * 4ULL;
                            const auto pixel = (y * extent + x) * 4U;
                            for (unsigned channel = 0U; channel < 3U; ++channel)
                                {
                                const auto value                = hdr . pixels[sample + channel];
                                image . pixels[pixel + channel] = display(value / (1.0F + value));
                                }
                            image . pixels[pixel + 3U] = 255;
                            }
                        }
                    return square_thumbnail(image);
                    }
                }
            catch (const std::exception &)
                {
                return {};
                }
            return {};
            }

        Microsoft::WRL::ComPtr <ID3D12Resource> upload(
                graphics::Device &          device,
                ID3D12GraphicsCommandList & list,
                const platform::RgbaImage & image
                )
            {
            constexpr std::size_t row_bytes = extent * 4;
            const auto            pixels    = std::as_bytes(std::span(image . pixels));
            std::vector <std::byte> padded(extent * pitch);
            for (unsigned y = 0U; y < extent; ++y)
                {
                static_cast <void>(std::ranges::copy(pixels . subspan(y * row_bytes, row_bytes), padded . data() + y * pitch));
                }
            auto staging = device . upload(padded);
            auto texture = graphics::create_texture_2d(
                                                       device . native(),
                                                       extent,
                                                       extent,
                                                       DXGI_FORMAT_R8G8B8A8_UNORM,
                                                       D3D12_RESOURCE_FLAG_NONE,
                                                       D3D12_RESOURCE_STATE_COPY_DEST,
                                                       nullptr,
                                                       L"Asset browser thumbnail"
                                                      );
            D3D12_TEXTURE_COPY_LOCATION input{};
            input . pResource                   = staging . Get();
            input . Type                        = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
            input . PlacedFootprint . Footprint = {DXGI_FORMAT_R8G8B8A8_UNORM, extent, extent, 1U, pitch};
            D3D12_TEXTURE_COPY_LOCATION destination{};
            destination . pResource = texture . Get();
            destination . Type      = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
            list . CopyTextureRegion(&destination, 0U, 0U, 0U, &input, nullptr);
            graphics::Device::transition(
                                         list,
                                         *texture . Get(),
                                         D3D12_RESOURCE_STATE_COPY_DEST,
                                         D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
                                        );
            ID3D12Resource * keep[]{staging . Get(), texture . Get()};
            device . retain_upload_targets(keep);
            return texture;
            }
        } // namespace

    bool AssetThumbnails::poll()
        {
        if (!pending_ || pending_ -> result . wait_for(std::chrono::seconds(0)) != std::future_status::ready)
            return false;
        auto       pixels = pending_ -> result . get();
        const auto entry  = entries_ . find(pending_ -> id);
        if (entry != entries_ . end() && pending_ -> epoch == epoch_)
            entry -> second . pixels = std::move(pixels);
        pending_ . reset();
        return true;
        }

    void AssetThumbnails::clear()
        {
        ++epoch_;
        entries_ . clear();
        }

    void AssetThumbnails::append(
            graphics::Device &               device,
            ID3D12GraphicsCommandList &      list,
            const ui::DrawList &             draw,
            const assets::AssetDatabase &    database,
            const Workspace &                workspace,
            std::vector <ui::ImageBinding> & images
            )
        {
        ++frame_;
        for (const auto & item : draw . commands())
            {
            if (images . size() >= 256ULL)
                break;
            const auto id = item . texture;
            if (item . type != ui::DrawType::Image || id < native_begin || id >= native_end ||
                std::ranges::find(images, id, &ui::ImageBinding::id) != images . end())
                continue;
            auto found = entries_ . find(id);
            if (found == entries_ . end() && !pending_)
                {
                const auto records = database . records();
                const auto asset   = std::ranges::find_if(
                                                          records,
                                                          [&](const auto & record)
                                                              {
                                                              return workspace . native_asset_thumbnail(record . id) == id;
                                                              }
                                                         );
                if (asset == records . end())
                    continue;
                found = entries_ . try_emplace(id) . first;
                pending_ . emplace(Pending{id, epoch_, std::async(std::launch::async, preview_native, database, asset -> id)});
                }
            if (found == entries_ . end())
                continue;
            auto & entry = found -> second;
            entry . used = frame_;
            if (entry . pixels)
                {
                entry . texture = upload(device, list, *entry . pixels);
                entry . pixels . reset();
                }
            if (entry . texture)
                images . push_back({item . texture, entry . texture . Get(), DXGI_FORMAT_R8G8B8A8_UNORM});
            }
        if (entries_ . size() > cache_capacity)
            {
            const auto oldest = std::ranges::min_element(entries_, {}, [](const auto & item) { return item . second . used; });
            if (oldest -> second . used != frame_ && (!pending_ || oldest -> first != pending_ -> id))
                entries_ . erase(oldest);
            }
        }
    } // namespace tajs::editor
