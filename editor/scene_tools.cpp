#include "editor/scene_tools.h"

#include <DirectXCollision.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <limits>
#include <ranges>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace tajs::editor
    {
    namespace
        {
        using namespace DirectX;

        struct Ray
            {
            XMFLOAT3 origin;
            XMFLOAT3 direction;
            float    limit;
            };

        Ray viewport_ray(scene::Camera const & camera, float const x, float const y, float const width, float const height)
            {
            auto const  projection = camera . projection(width / height);
            float const screen_x   = ((x + 0.5F) / width) * 2.0F - 1.0F;
            float const screen_y   = 1.0F - ((y + 0.5F) / height) * 2.0F;
            auto const  forward    = camera . forward();
            auto const  right      = XMVector3Normalize(XMVector3Cross(XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F), forward));
            auto const  up         = XMVector3Cross(forward, right);
            auto const  direction  = XMVector3Normalize(
                                                        forward + right * (screen_x / XMVectorGetX(projection . r[0])) +
                                                        up * (screen_y / XMVectorGetY(projection . r[1]))
                                                       );
            float const clip_scale = 1.0F / XMVectorGetX(XMVector3Dot(direction, forward));
            Ray         ray{};
            XMStoreFloat3(&ray . origin, XMLoadFloat3(&camera . position) + direction * (camera . near_distance_m * clip_scale));
            XMStoreFloat3(&ray . direction, direction);
            ray . limit = (camera . far_distance_m - camera . near_distance_m) * clip_scale;
            return ray;
            }

        float mesh_hit(Ray const & ray, assets::MeshAsset const & mesh)
            {
            auto const  origin    = XMLoadFloat3(&ray . origin);
            auto const  direction = XMLoadFloat3(&ray . direction);
            auto const  min       = XMLoadFloat3(&mesh . min);
            auto const  max       = XMLoadFloat3(&mesh . max);
            BoundingBox box;
            XMStoreFloat3(&box . Center, (min + max) * 0.5F);
            XMStoreFloat3(&box . Extents, (max - min) * 0.5F);
            float distance = 0.0F;
            if (!box . Intersects(origin, direction, distance))
                {
                return std::numeric_limits <float>::infinity();
                }

            float nearest = std::numeric_limits <float>::infinity();
            for (std::size_t triangle = 0ULL; triangle + 2ULL < mesh . indices . size(); triangle += 3ULL)
                {
                auto const a = XMLoadFloat3(&mesh . vertices[mesh . indices[triangle]] . position);
                auto const b = XMLoadFloat3(&mesh . vertices[mesh . indices[triangle + 1ULL]] . position);
                auto const c = XMLoadFloat3(&mesh . vertices[mesh . indices[triangle + 2ULL]] . position);
                if (TriangleTests::Intersects(origin, direction, a, b, c, distance))
                    {
                    nearest = std::min(nearest, distance);
                    }
                }
            return nearest;
            }

        float section_hit(Ray const & ray, scene::EvaluatedStaticMeshSection const & section)
            {
            auto const inverse   = XMMatrixInverse(nullptr, XMLoadFloat4x4(&section . transform));
            auto const direction = XMVector3TransformNormal(XMLoadFloat3(&ray . direction), inverse);
            auto const scale     = XMVectorGetX(XMVector3Length(direction));
            if (!(scale > 0.0F) || !std::isfinite(scale))
                {
                return std::numeric_limits <float>::infinity();
                }
            Ray local{};
            XMStoreFloat3(&local . origin, XMVector3TransformCoord(XMLoadFloat3(&ray . origin), inverse));
            XMStoreFloat3(&local . direction, direction / scale);
            local . limit = ray . limit * scale;
            return mesh_hit(local, *section . mesh) / scale;
            }
        } // namespace

    std::vector <OutlinerEntry> scene_outliner(scene::LevelDocument const & document)
        {
        std::unordered_map <scene::EntityId, std::vector <std::size_t>> children;
        for (std::size_t index = 0ULL; index < document . objects . size(); ++index)
            {
            children[document . objects[index] . parent] . push_back(index);
            }
        std::vector <OutlinerEntry> ordered, pending;
        ordered . reserve(document . objects . size());
        auto const push_children = [&](scene::EntityId parent, unsigned const depth)
            {
            if (auto const found = children . find(parent); found != children . end())
                {
                for (auto const item : found -> second | std::views::reverse)
                    {
                    pending . push_back({.object = item, .depth = depth});
                    }
                }
            };
        push_children(0ULL, 0U);
        while (!pending . empty())
            {
            auto const entry = pending . back();
            pending . pop_back();
            ordered . push_back(entry);
            if (auto const id = document . objects[entry . object] . id)
                {
                push_children(id, entry . depth + 1U);
                }
            }
        return ordered;
        }

    ViewportScene viewport_scene(scene::LevelDocument const & authored, std::unordered_set <scene::EntityId> const & hidden)
        {
        ViewportScene result;
        bool          has_hidden = false;
        if (!hidden . empty())
            {
            result . hidden . resize(authored . objects . size());
            std::vector <std::uint8_t> ancestry;
            for (auto const & entry : scene_outliner(authored))
                {
                ancestry . resize(entry . depth);
                bool const inherited = !ancestry . empty() && ancestry . back() != 0;
                bool const invisible = inherited || hidden . contains(authored . objects[entry . object] . id);
                auto const flag      = invisible ? std::uint8_t{1} : std::uint8_t{0};
                result . hidden[entry . object] = flag;
                ancestry . push_back(flag);
                has_hidden = has_hidden || invisible;
                }
            }
        if (!has_hidden)
            {
            return result;
            }
        auto &      preview = result . preview . emplace(authored);
        std::size_t written = 0ULL;
        for (std::size_t index = 0ULL; index < preview . objects . size(); ++index)
            {
            if (!result . is_hidden(index))
                {
                if (written != index)
                    {
                    preview . objects[written] = std::move(preview . objects[index]);
                    }
                ++written;
                }
            else
                {
                auto const id = preview . objects[index] . id;
                if (id == preview . active_camera)
                    {
                    preview . active_camera = 0ULL;
                    }
                if (id == preview . active_environment)
                    {
                    preview . active_environment = 0ULL;
                    }
                if (id == preview . active_sun)
                    {
                    preview . active_sun = 0ULL;
                    }
                }
            }
        preview . objects . resize(written);
        return result;
        }

    scene::EntityId pick_object(
            scene::EvaluatedWorld const & world,
            scene::Camera const &         camera,
            float const                   x,
            float const                   y,
            float const                   width,
            float const                   height
            )
        {
        if (width <= 0.0F || height <= 0.0F)
            {
            return 0ULL;
            }
        auto const      ray      = viewport_ray(camera, x, y, width, height);
        scene::EntityId selected = 0ULL;
        float           nearest  = ray . limit;
        auto const      consider = [&](scene::EntityId entity, float const distance)
            {
            if (distance < nearest)
                {
                nearest  = distance;
                selected = entity;
                }
            };
        for (auto const & section : world . sections)
            {
            consider(section . id, section_hit(ray, section));
            }
        for (auto const & light : world . local_lights)
            {
            BoundingSphere const marker{light . position, scene::local_light_marker_radius};
            float                distance = 0.0F;
            if (marker . Intersects(XMLoadFloat3(&ray . origin), XMLoadFloat3(&ray . direction), distance))
                {
                consider(light . entity, std::max(distance, 0.0F));
                }
            }
        return selected;
        }

    scene::Bounds entity_bounds(scene::EvaluatedWorld const & world, scene::EntityId entity, FXMMATRIX transform)
        {
        std::optional <scene::Bounds> result;
        for (auto const & section : world . sections)
            {
            if (section . id != entity)
                {
                continue;
                }
            if (!result)
                {
                result = section . bounds;
                }
            else
                {
                XMStoreFloat3(&result -> min, XMVectorMin(XMLoadFloat3(&result -> min), XMLoadFloat3(&section . bounds . min)));
                XMStoreFloat3(&result -> max, XMVectorMax(XMLoadFloat3(&result -> max), XMLoadFloat3(&section . bounds . max)));
                }
            }
        if (result)
            {
            return *result;
            }
        auto const    extent = XMVectorReplicate(scene::local_light_marker_radius);
        scene::Bounds point{};
        XMStoreFloat3(&point . min, transform . r[3] - extent);
        XMStoreFloat3(&point . max, transform . r[3] + extent);
        return point;
        }

    std::optional <XMFLOAT3> viewport_plane_point(
            scene::Camera const & camera,
            XMFLOAT2              pixel,
            XMFLOAT2              viewport,
            XMFLOAT3              point,
            XMFLOAT3              normal
            )
        {
        if (viewport . x <= 0.0F || viewport . y <= 0.0F)
            {
            return std::nullopt;
            }
        Ray const  ray          = viewport_ray(camera, pixel . x, pixel . y, viewport . x, viewport . y);
        auto const direction    = XMLoadFloat3(&ray . direction);
        auto const origin       = XMLoadFloat3(&ray . origin);
        auto const plane_normal = XMLoadFloat3(&normal);
        auto const denominator  = XMVectorGetX(XMVector3Dot(direction, plane_normal));
        if (std::abs(denominator) < 1e-5F)
            {
            return std::nullopt;
            }
        float const distance = XMVectorGetX(XMVector3Dot(XMLoadFloat3(&point) - origin, plane_normal)) / denominator;
        if (!(distance > 0.0F && distance < ray . limit))
            {
            return std::nullopt;
            }
        XMFLOAT3 result{};
        XMStoreFloat3(&result, origin + direction * distance);
        return result;
        }

    std::wstring wide(std::string_view const text)
        {
        if (text . empty())
            {
            return {};
            }
        if (!std::in_range <int>(text . size()))
            {
            throw std::length_error("UTF-8 input is too long for Windows text conversion.");
            }
        auto const   length = static_cast <int>(text . size());
        auto const   count  = MultiByteToWideChar(CP_UTF8, 0UL, text . data(), length, nullptr, 0);
        if (count == 0)
            {
            throw std::runtime_error("Could not measure UTF-8 text.");
            }
        std::wstring converted(static_cast <std::size_t>(count), L'\0');
        if (MultiByteToWideChar(CP_UTF8, 0UL, text . data(), length, converted . data(), count) != count)
            {
            throw std::runtime_error("Could not convert UTF-8 text.");
            }
        return converted;
        }

    std::string utf8(std::wstring_view const text)
        {
        if (text . empty())
            {
            return {};
            }
        if (!std::in_range <int>(text . size()))
            {
            throw std::length_error("Wide text is too long for Windows text conversion.");
            }
        auto const length = static_cast <int>(text . size());
        auto const count  = WideCharToMultiByte(
                                              CP_UTF8,
                                              0UL,
                                              text . data(),
                                              length,
                                              nullptr,
                                              0,
                                              nullptr,
                                              nullptr
                                             );
        if (count == 0)
            {
            throw std::runtime_error("Could not measure wide text.");
            }
        std::string converted(static_cast <std::size_t>(count), '\0');
        if (WideCharToMultiByte(CP_UTF8, 0UL, text . data(), length, converted . data(), count, nullptr, nullptr) != count)
            {
            throw std::runtime_error("Could not encode editor text as UTF-8.");
            }
        return converted;
        }
    } // namespace tajs::editor
