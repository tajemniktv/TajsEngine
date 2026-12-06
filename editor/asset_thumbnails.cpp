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
        constexpr unsigned    extent         = 96U;
        constexpr unsigned    pitch          = 512U;
        constexpr std::size_t cache_capacity = 160;
        constexpr auto        native_begin   = 1ULL << 61;
        constexpr auto        native_end     = 1ULL << 62;

        struct PreviewMesh
            {
            std::shared_ptr <assets::MeshAsset const> geometry;
            XMFLOAT4X4                                transform;
            XMFLOAT3                                  color;
            };

        float edge(float const x, float const y, XMFLOAT3 a, XMFLOAT3 b)
            {
            return (x - a . x) * (b . y - a . y) - (y - a . y) * (b . x - a . x);
            }

        std::uint8_t display(float value)
            {
            if (std::isnan(value))
                {
                return 0U;
                }
            value            = std::clamp(value, 0.0F, 1.0F);
            float const srgb = value <= 0.0031308F ? 12.92F * value : 1.055F * std::pow(value, 1.0F / 2.4F) - 0.055F;
            return static_cast <std::uint8_t>(std::lround(255.0F * srgb));
            }

        std::optional <platform::RgbaImage> preview_meshes(std::span <PreviewMesh const> meshes)
            {
            auto const view    = XMMatrixLookAtLH(XMVectorSet(1.8F, 1.3F, -2.2F, 0.0F), XMVectorZero(), XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F));
            XMVECTOR   minimum = XMVectorReplicate(INFINITY), maximum = XMVectorReplicate(-INFINITY);
            for (auto const & instance : meshes)
                {
                auto const & mesh      = instance . geometry;
                auto const   transform = XMLoadFloat4x4(&instance . transform) * view;
                for (unsigned corner = 0U; corner < 8U; ++corner)
                    {
                    auto const point = XMVectorSet(
                                                   corner & 1U ? mesh -> max . x : mesh -> min . x,
                                                   corner & 2U ? mesh -> max . y : mesh -> min . y,
                                                   corner & 4U ? mesh -> max . z : mesh -> min . z,
                                                   1.0F
                                                  );
                    auto const projected = XMVector3TransformCoord(point, transform);
                    minimum              = XMVectorMin(minimum, projected);
                    maximum              = XMVectorMax(maximum, projected);
                    }
                }
            auto const range = maximum - minimum;
            auto const span  = std::max(XMVectorGetX(range), XMVectorGetY(range));
            if (!std::isfinite(span) || span <= 0.0001F)
                {
                return std::nullopt;
                }
            auto const          center = (maximum + minimum) * 0.5F;
            auto const          scale  = static_cast <float>(extent - 12U) / span;
            constexpr auto      center_pixel = static_cast <float>(extent) * 0.5F;
            platform::RgbaImage result{.width = extent, .height = extent, .pixels = std::vector <std::uint8_t>(extent * extent * 4U)};
            std::vector <float> depth(extent * extent, INFINITY);
            std::size_t         triangles = 0ULL;
            for (auto const & instance : meshes)
                {
                triangles += instance . geometry -> indices . size() / 3ULL;
                }
            // Large imports stay bounded and share the same thumbnail view.
            auto const  stride   = std::max <std::size_t>(1, (triangles + 159'999ULL) / 160'000ULL);
            std::size_t triangle = 0ULL;
            for (auto const & instance : meshes)
                {
                auto const & mesh      = *instance . geometry;
                auto const   transform = XMLoadFloat4x4(&instance . transform) * view;
                for (std::size_t t = 0ULL; t + 2ULL < mesh . indices . size(); t += 3ULL)
                    {
                    auto const sampled = triangle % stride == 0ULL;
                    ++triangle;
                    if (!sampled)
                        {
                        continue;
                        }
                    std::array <XMFLOAT3, 3> screen{};
                    std::array <XMVECTOR, 3> points{};
                    for (unsigned i = 0U; i < 3U; ++i)
                        {
                        points[i] = XMVector3TransformCoord(XMLoadFloat3(&mesh . vertices[mesh . indices[t + i]] . position), transform);
                        XMStoreFloat3(&screen[i], (points[i] - center) * scale);
                        screen[i] . x += center_pixel;
                        screen[i] . y = center_pixel - screen[i] . y;
                        }
                    auto const  [a, b, c] = screen;
                    float const area      = edge(a . x, a . y, b, c);
                    if (!std::isfinite(area) || std::abs(area) < 0.00001F)
                        {
                        continue;
                        }
                    auto const min_x = std::floor(std::min({a . x, b . x, c . x}));
                    auto const max_x = std::ceil(std::max({a . x, b . x, c . x}));
                    auto const min_y = std::floor(std::min({a . y, b . y, c . y}));
                    auto const max_y = std::ceil(std::max({a . y, b . y, c . y}));
                    constexpr auto last_pixel = static_cast <float>(extent - 1U);
                    if (max_x < 0.0F || min_x > last_pixel || max_y < 0.0F || min_y > last_pixel)
                        {
                        continue;
                        }
                    auto const left   = static_cast <std::size_t>(std::max(0.0F, min_x));
                    auto const right  = static_cast <std::size_t>(std::min(last_pixel, max_x));
                    auto const top    = static_cast <std::size_t>(std::max(0.0F, min_y));
                    auto const bottom = static_cast <std::size_t>(std::min(last_pixel, max_y));
                    auto const normal = XMVector3Normalize(XMVector3Cross(points[1ULL] - points[0ULL], points[2ULL] - points[0ULL]));
                    float const light = 0.26F + 0.74F * std::abs(XMVectorGetX(XMVector3Dot(normal, XMVectorSet(0.27F, 0.69F, -0.67F, 0.0F))));
                    auto const base = instance . color;
                    std::array const color{
                            display(base . x * light),
                            display(base . y * light),
                            display(base . z * light),
                            std::uint8_t{255}
                            };
                    for (auto y = top; y <= bottom; ++y)
                        {
                        for (auto x = left; x <= right; ++x)
                            {
                            auto const  sample_x = static_cast <float>(x) + .5F;
                            auto const  sample_y = static_cast <float>(y) + .5F;
                            float const u = edge(sample_x, sample_y, b, c) / area;
                            float const v = edge(sample_x, sample_y, c, a) / area;
                            float const w = 1.0F - u - v;
                            if (!(u >= 0.0F && v >= 0.0F && w >= 0.0F))
                                {
                                continue;
                                }
                            float const z     = u * a . z + v * b . z + w * c . z;
                            auto const  pixel = y * static_cast <std::size_t>(extent) + x;
                            if (!std::isfinite(z) || z >= depth[pixel])
                                {
                                continue;
                                }
                            depth[pixel] = z;
                            std::ranges::copy(color, result . pixels . data() + pixel * 4ULL);
                            }
                        }
                    }
                }
            return result;
            }

        platform::RgbaImage square_thumbnail(platform::RgbaImage const & image)
            {
            auto const row_bytes = static_cast <std::size_t>(image . width) * 4ULL;
            if (image . width > extent || image . height > extent || image . pixels . size() != row_bytes * image . height)
                {
                throw std::invalid_argument("Invalid asset thumbnail image dimensions.");
                }
            platform::RgbaImage result{.width = extent, .height = extent, .pixels = std::vector <std::uint8_t>(extent * extent * 4U)};
            auto const          source = std::span(image . pixels);
            auto const          x = (extent - image . width) / 2U;
            auto const          y = (extent - image . height) / 2U;
            for (unsigned row = 0U; row < image . height; ++row)
                {
                auto * destination = result . pixels . data() + ((y + row) * extent + x) * 4U;
                static_cast <void>(std::ranges::copy(source . subspan(row * row_bytes, row_bytes), destination));
                }
            return result;
            }

        platform::RgbaImage preview_material(assets::SurfaceMaterial const & material)
            {
            platform::RgbaImage result{.width = extent, .height = extent, .pixels = std::vector <std::uint8_t>(extent * extent * 4U)};
            auto const          light  = XMVector3Normalize(XMVectorSet(-.55F, .65F, .75F, 0.0F));
            auto const          half   = XMVector3Normalize(light + XMVectorSet(0.0F, 0.0F, 1.0F, 0.0F));
            auto const          base   = XMLoadFloat3(&material . base_color);
            auto const          f0     = XMVectorLerp(XMVectorReplicate(.04F * material . specular_factor), base, material . metallic);
            auto const          spread = std::max(.13F, material . roughness);
            for (unsigned y = 0U; y < extent; ++y)
                {
                for (unsigned x = 0U; x < extent; ++x)
                    {
                    constexpr float center = static_cast <float>(extent) * .5F;
                    constexpr float radius = static_cast <float>(extent) * .43F;
                    auto const nx = (static_cast <float>(x) + .5F - center) / radius;
                    auto const ny = (center - static_cast <float>(y) - .5F) / radius;
                    auto const r2 = nx * nx + ny * ny;
                    if (r2 >= 1.0F)
                        {
                        continue;
                        }
                    auto const normal    = XMVectorSet(nx, ny, std::sqrt(1.0F - r2), 0.0F);
                    auto const lambert   = std::max(0.F, XMVectorGetX(XMVector3Dot(normal, light)));
                    auto const highlight = std::pow(std::max(0.F, XMVectorGetX(XMVector3Dot(normal, half))), 2.0F / (spread * spread));
                    auto const glossy    = (.25F + 1.5F * highlight / (.25F + spread)) * (.5F + .5F * lambert);
                    XMFLOAT3   color{};
                    XMStoreFloat3(&color, base * ((.10F + .84F * lambert) * (1.0F - material . metallic)) + f0 * glossy);
                    auto const offset           = (y * extent + x) * 4U;
                    result . pixels[offset]     = display(color . x);
                    result . pixels[offset + 1U] = display(color . y);
                    result . pixels[offset + 2U] = display(color . z);
                    result . pixels[offset + 3U] = 255;
                    }
                }
            return result;
            }

        std::optional <platform::RgbaImage> preview_native(assets::AssetDatabase const & database, assets::AssetId id)
            {
            try
                {
                auto const * record = database . find(id);
                if (!record)
                    {
                    return {};
                    }
                if (auto const * texture = record -> get <assets::Texture2DAsset>())
                    {
                    return square_thumbnail(assets::decoded_texture(texture -> image -> encoded, extent));
                    }
                if (record -> get <assets::MaterialAsset>() || record -> get <assets::MaterialInstanceAsset>())
                    {
                    return preview_material(database . resolve_authored_material(id) . surface);
                    }
                if (auto const * mesh = record -> get <assets::StaticMeshAsset>())
                    {
                    std::vector <PreviewMesh> inputs;
                    XMFLOAT4X4                identity{};
                    XMStoreFloat4x4(&identity, XMMatrixIdentity());
                    for (auto const & primitive : mesh -> primitives)
                        {
                        auto const material = mesh -> slots . at(primitive . slot) . material;
                        auto const surface  = material ?
                                                  database . resolve_authored_material(material) . surface :
                                                  assets::SurfaceMaterial{};
                        inputs . push_back({.geometry = primitive . mesh, .transform = identity, .color = surface . base_color});
                        }
                    return preview_meshes(inputs);
                    }
                if (auto const * composition = record -> get <assets::CompositionAsset>())
                    {
                    scene::LevelDocument document;
                    scene::instantiate_composition(document, *composition, database);
                    auto const                world = scene::evaluate_world(document, database);
                    std::vector <PreviewMesh> meshes;
                    for (auto const & section : world . sections)
                        {
                        meshes . push_back({.geometry = section . mesh, .transform = section . transform, .color = section . material . base_color});
                        }
                    return preview_meshes(meshes);
                    }
                if (auto const * environment = record -> get <assets::EnvironmentTextureAsset>())
                    {
                    auto const hdr = platform::decode_radiance_hdr(environment -> encoded);
                    double const aspect = static_cast <double>(hdr . height) / static_cast <double>(hdr . width);
                    auto const height = std::max(1U, static_cast <unsigned>((std::min)(1.0, aspect) * static_cast <double>(extent)));
                    platform::RgbaImage image{.width = extent, .height = height, .pixels = std::vector <std::uint8_t>(extent * height * 4U)};
                    for (unsigned y = 0U; y < height; ++y)
                        {
                        for (unsigned x = 0U; x < extent; ++x)
                            {
                            auto const row = static_cast <std::size_t>(y) * hdr . height / height;
                            auto const column = static_cast <std::size_t>(x) * hdr . width / static_cast <std::size_t>(extent);
                            auto const sample = (row * hdr . width + column) * 4ULL;
                            auto const pixel = (y * extent + x) * 4U;
                            for (unsigned channel = 0U; channel < 3U; ++channel)
                                {
                                auto const value                = hdr . pixels[sample + channel];
                                image . pixels[pixel + channel] = display(value / (1.0F + value));
                                }
                            image . pixels[pixel + 3U] = 255;
                            }
                        }
                    return square_thumbnail(image);
                    }
                }
            catch (std::exception const &)
                {
                return {};
                }
            return {};
            }

        Microsoft::WRL::ComPtr <ID3D12Resource> upload(
                graphics::Device &          device,
                ID3D12GraphicsCommandList & list,
                platform::RgbaImage const & image
                )
            {
            constexpr std::size_t row_bytes = extent * 4U;
            auto const            pixels    = std::as_bytes(std::span(image . pixels));
            std::vector <std::byte> padded(extent * pitch);
            for (unsigned y = 0U; y < extent; ++y)
                {
                static_cast <void>(std::ranges::copy(pixels . subspan(y * row_bytes, row_bytes), padded . data() + y * pitch));
                }
            auto const staging = device . upload(padded);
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
            input . PlacedFootprint . Footprint = {.Format = DXGI_FORMAT_R8G8B8A8_UNORM, .Width = extent, .Height = extent, .Depth = 1U, .RowPitch = pitch};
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
            {
            return false;
            }
        auto pixels = pending_ -> result . get();
        if (auto const entry = entries_ . find(pending_ -> id); entry != entries_ . end() && pending_ -> epoch == epoch_)
            {
            entry -> second . pixels = std::move(pixels);
            }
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
            ui::DrawList const &             draw,
            assets::AssetDatabase const &    database,
            Workspace const &                workspace,
            std::vector <ui::ImageBinding> & images
            )
        {
        ++frame_;
        for (auto const & item : draw . commands())
            {
            if (images . size() >= 256ULL)
                {
                break;
                }
            auto const id = item . texture;
            if (item . type != ui::DrawType::Image || id < native_begin || id >= native_end ||
                std::ranges::find(images, id, &ui::ImageBinding::id) != images . end())
                {
                continue;
                }
            auto found = entries_ . find(id);
            if (found == entries_ . end() && !pending_)
                {
                auto const records = database . records();
                auto const asset   = std::ranges::find_if(
                                                          records,
                                                          [&](auto const & record)
                                                              {
                                                              return workspace . native_asset_thumbnail(record . id) == id;
                                                              }
                                                         );
                if (asset == records . end())
                    {
                    continue;
                    }
                found = entries_ . try_emplace(id) . first;
                pending_ . emplace(Pending{.id = id, .epoch = epoch_, .result = std::async(std::launch::async, preview_native, database, asset -> id)});
                }
            if (found == entries_ . end())
                {
                continue;
                }
            auto & entry = found -> second;
            entry . used = frame_;
            if (entry . pixels)
                {
                entry . texture = upload(device, list, *entry . pixels);
                entry . pixels . reset();
                }
            if (entry . texture)
                {
                images . push_back({.id = item . texture, .resource = entry . texture . Get(), .format = DXGI_FORMAT_R8G8B8A8_UNORM});
                }
            }
        if (entries_ . size() > cache_capacity)
            {
            if (auto const oldest = std::ranges::min_element(entries_, {}, [](auto const & item) { return item . second . used; });
                oldest -> second . used != frame_ && (!pending_ . has_value() || oldest -> first != pending_ -> id))
                {
                entries_ . erase(oldest);
                }
            }
        }
    } // namespace tajs::editor
