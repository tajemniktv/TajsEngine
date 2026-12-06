#include "editor/scene_tools.h"

#include <DirectXCollision.h>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <limits>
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

        Ray viewport_ray(const scene::Camera & camera, float x, float y, float width, float height)
            {
            const auto  projection = camera . projection(width / height);
            const float screen_x   = ((x + 0.5f) / width) * 2.0F - 1.0F;
            const float screen_y   = 1.0F - ((y + 0.5f) / height) * 2.0F;
            const auto  forward    = camera . forward();
            const auto  right      = XMVector3Normalize(XMVector3Cross(XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F), forward));
            const auto  up         = XMVector3Cross(forward, right);
            const auto  direction  = XMVector3Normalize(
                                                        forward + right * (screen_x / XMVectorGetX(projection . r[0])) +
                                                        up * (screen_y / XMVectorGetY(projection . r[1]))
                                                       );
            const float clip_scale = 1.0F / XMVectorGetX(XMVector3Dot(direction, forward));
            Ray         ray{};
            XMStoreFloat3(&ray . origin, XMLoadFloat3(&camera . position) + direction * (camera . near_distance_m * clip_scale));
            XMStoreFloat3(&ray . direction, direction);
            ray . limit = (camera . far_distance_m - camera . near_distance_m) * clip_scale;
            return ray;
            }

        float mesh_hit(const Ray & ray, const assets::MeshAsset & mesh)
            {
            const auto  origin    = XMLoadFloat3(&ray . origin);
            const auto  direction = XMLoadFloat3(&ray . direction);
            const auto  min       = XMLoadFloat3(&mesh . min);
            const auto  max       = XMLoadFloat3(&mesh . max);
            BoundingBox box;
            XMStoreFloat3(&box . Center, (min + max) * 0.5f);
            XMStoreFloat3(&box . Extents, (max - min) * 0.5f);
            float distance = 0.0f;
            if (!box . Intersects(origin, direction, distance))
                {
                return std::numeric_limits <float>::infinity();
                }

            float nearest = std::numeric_limits <float>::infinity();
            for (std::size_t triangle = 0ULL; triangle + 2ULL < mesh . indices . size(); triangle += 3ULL)
                {
                const auto a = XMLoadFloat3(&mesh . vertices[mesh . indices[triangle]] . position);
                const auto b = XMLoadFloat3(&mesh . vertices[mesh . indices[triangle + 1ULL]] . position);
                const auto c = XMLoadFloat3(&mesh . vertices[mesh . indices[triangle + 2ULL]] . position);
                if (TriangleTests::Intersects(origin, direction, a, b, c, distance))
                    {
                    nearest = std::min(nearest, distance);
                    }
                }
            return nearest;
            }

        float section_hit(const Ray & ray, const scene::EvaluatedStaticMeshSection & section)
            {
            const auto inverse   = XMMatrixInverse(nullptr, XMLoadFloat4x4(&section . transform));
            const auto direction = XMVector3TransformNormal(XMLoadFloat3(&ray . direction), inverse);
            const auto scale     = XMVectorGetX(XMVector3Length(direction));
            if (!(scale > 0.0F) || !std::isfinite(scale))
                return std::numeric_limits <float>::infinity();
            Ray local;
            XMStoreFloat3(&local . origin, XMVector3TransformCoord(XMLoadFloat3(&ray . origin), inverse));
            XMStoreFloat3(&local . direction, direction / scale);
            local . limit = ray . limit * scale;
            return mesh_hit(local, *section . mesh) / scale;
            }
        } // namespace

    std::vector <OutlinerEntry> scene_outliner(const scene::LevelDocument & document)
        {
        std::unordered_map <scene::EntityId, std::vector <std::size_t>> children;
        for (std::size_t index = 0ULL; index < document . objects . size(); ++index)
            {
            children[document . objects[index] . parent] . push_back(index);
            }
        std::vector <OutlinerEntry> ordered, pending;
        ordered . reserve(document . objects . size());
        const auto push_children = [&](scene::EntityId parent, unsigned depth)
            {
            if (const auto found = children . find(parent); found != children . end())
                {
                for (auto item = found -> second . rbegin(); item != found -> second . rend(); ++item)
                    {
                    pending . push_back({*item, depth});
                    }
                }
            };
        push_children(0ULL, 0U);
        while (!pending . empty())
            {
            const auto entry = pending . back();
            pending . pop_back();
            ordered . push_back(entry);
            if (const auto id = document . objects[entry . object] . id)
                {
                push_children(id, entry . depth + 1U);
                }
            }
        return ordered;
        }

    ViewportScene viewport_scene(const scene::LevelDocument & authored, const std::unordered_set <scene::EntityId> & hidden)
        {
        ViewportScene result;
        bool          has_hidden = false;
        if (!hidden . empty())
            {
            result . hidden . resize(authored . objects . size());
            std::vector <std::uint8_t> ancestry;
            for (const auto & entry : scene_outliner(authored))
                {
                ancestry . resize(entry . depth);
                const bool inherited = !ancestry . empty() && ancestry . back() != 0;
                const bool invisible = inherited || hidden . contains(authored . objects[entry . object] . id);
                const auto flag      = invisible ? std::uint8_t{1} : std::uint8_t{0};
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
                const auto id = preview . objects[index] . id;
                if (id == preview . active_camera)
                    preview . active_camera = 0ULL;
                if (id == preview . active_environment)
                    preview . active_environment = 0ULL;
                if (id == preview . active_sun)
                    preview . active_sun = 0ULL;
                }
            }
        preview . objects . resize(written);
        return result;
        }

    scene::EntityId pick_object(
            const scene::EvaluatedWorld & world,
            const scene::Camera &         camera,
            float                         x,
            float                         y,
            float                         width,
            float                         height
            )
        {
        if (width <= 0.0F || height <= 0.0F)
            return 0ULL;
        const auto      ray      = viewport_ray(camera, x, y, width, height);
        scene::EntityId selected = 0ULL;
        float           nearest  = ray . limit;
        const auto      consider = [&](scene::EntityId entity, float distance)
            {
            if (distance < nearest)
                {
                nearest  = distance;
                selected = entity;
                }
            };
        for (const auto & section : world . sections)
            consider(section . id, section_hit(ray, section));
        for (const auto & light : world . local_lights)
            {
            const BoundingSphere marker{light . position, scene::local_light_marker_radius};
            float                distance = 0.0f;
            if (marker . Intersects(XMLoadFloat3(&ray . origin), XMLoadFloat3(&ray . direction), distance))
                {
                consider(light . entity, std::max(distance, 0.0f));
                }
            }
        return selected;
        }

    scene::Bounds entity_bounds(const scene::EvaluatedWorld & world, scene::EntityId entity, FXMMATRIX transform)
        {
        std::optional <scene::Bounds> result;
        for (const auto & section : world . sections)
            {
            if (section . id != entity)
                continue;
            if (!result)
                result = section . bounds;
            else
                {
                XMStoreFloat3(&result -> min, XMVectorMin(XMLoadFloat3(&result -> min), XMLoadFloat3(&section . bounds . min)));
                XMStoreFloat3(&result -> max, XMVectorMax(XMLoadFloat3(&result -> max), XMLoadFloat3(&section . bounds . max)));
                }
            }
        if (result)
            return *result;
        const auto    extent = XMVectorReplicate(scene::local_light_marker_radius);
        scene::Bounds point;
        XMStoreFloat3(&point . min, transform . r[3] - extent);
        XMStoreFloat3(&point . max, transform . r[3] + extent);
        return point;
        }

    std::optional <XMFLOAT3> viewport_plane_point(
            const scene::Camera & camera,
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
        const Ray  ray          = viewport_ray(camera, pixel . x, pixel . y, viewport . x, viewport . y);
        const auto direction    = XMLoadFloat3(&ray . direction);
        const auto origin       = XMLoadFloat3(&ray . origin);
        const auto plane_normal = XMLoadFloat3(&normal);
        const auto denominator  = XMVectorGetX(XMVector3Dot(direction, plane_normal));
        if (std::abs(denominator) < 1e-5f)
            {
            return std::nullopt;
            }
        const float distance = XMVectorGetX(XMVector3Dot(XMLoadFloat3(&point) - origin, plane_normal)) / denominator;
        if (!(distance > 0.0F && distance < ray . limit))
            {
            return std::nullopt;
            }
        XMFLOAT3 result;
        XMStoreFloat3(&result, origin + direction * distance);
        return result;
        }

    std::wstring wide(std::string_view text)
        {
        if (text . empty())
            {
            return {};
            }
        if (!std::in_range <int>(text . size()))
            throw std::length_error("UTF-8 input is too long for Windows text conversion.");
        const auto   length = static_cast <int>(text . size());
        const auto   count  = MultiByteToWideChar(CP_UTF8, 0UL, text . data(), length, nullptr, 0);
        if (count == 0)
            throw std::runtime_error("Could not measure UTF-8 text.");
        std::wstring converted(static_cast <std::size_t>(count), L'\0');
        if (MultiByteToWideChar(CP_UTF8, 0UL, text . data(), length, converted . data(), count) != count)
            throw std::runtime_error("Could not convert UTF-8 text.");
        return converted;
        }

    std::string utf8(std::wstring_view text)
        {
        if (text . empty())
            {
            return {};
            }
        if (!std::in_range <int>(text . size()))
            throw std::length_error("Wide text is too long for Windows text conversion.");
        const auto length = static_cast <int>(text . size());
        const auto count  = WideCharToMultiByte(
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
            throw std::runtime_error("Could not measure wide text.");
        std::string converted(static_cast <std::size_t>(count), '\0');
        if (WideCharToMultiByte(CP_UTF8, 0UL, text . data(), length, converted . data(), count, nullptr, nullptr) != count)
            throw std::runtime_error("Could not encode editor text as UTF-8.");
        return converted;
        }
    } // namespace tajs::editor
