#include "engine/scene/document.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::scene
    {
    namespace
        {
        using namespace DirectX;

        constexpr std::size_t root_node = std::numeric_limits <std::size_t>::max();

        bool invertible(FXMMATRIX transform)
            {
            if (XMMatrixIsNaN(transform) || XMMatrixIsInfinite(transform))
                {
                return false;
                }
            const float determinant = XMVectorGetX(XMMatrixDeterminant(transform));
            return std::isfinite(determinant) && determinant != 0.0f;
            }

        XMMATRIX local_transform(const SceneObject & object)
            {
            const auto & basis = object . local_basis;
            if (basis . _14 != 0.0f || basis . _24 != 0.0f || basis . _34 != 0.0f ||
                basis . _41 != 0.0f || basis . _42 != 0.0f || basis . _43 != 0.0f || basis . _44 != 1.0f)
                {
                throw std::invalid_argument(std::format("Entity {} must have an affine local basis without translation.", object . id));
                }
            auto transform   = XMLoadFloat4x4(&basis);
            transform . r[3] = XMVectorSetW(XMLoadFloat3(&object . position), 1.0f);
            return transform;
            }

        XMMATRIX parent_world(const SceneTransforms & transforms, EntityId parent)
            {
            if (parent == 0U)
                {
                return XMMatrixIdentity();
                }
            const auto index = transforms . index(parent);
            if (!index)
                {
                throw std::invalid_argument(std::format("Parent entity {} does not exist.", parent));
                }
            return transforms . world(*index);
            }

        void store_local_transform(SceneObject & object, FXMMATRIX local)
            {
            XMStoreFloat3(&object . position, local . r[3]);
            auto basis   = local;
            basis . r[0] = XMVectorSetW(basis . r[0], 0.0f);
            basis . r[1] = XMVectorSetW(basis . r[1], 0.0f);
            basis . r[2] = XMVectorSetW(basis . r[2], 0.0f);
            basis . r[3] = XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);
            XMStoreFloat4x4(&object . local_basis, basis);
            }

        std::size_t entity_index(const SceneTransforms & transforms, EntityId entity)
            {
            const auto index = transforms . index(entity);
            if (!index)
                {
                throw std::invalid_argument(std::format("Entity {} does not exist.", entity));
                }
            return *index;
            }

        XMMATRIX without_position(FXMMATRIX transform)
            {
            auto basis   = transform;
            basis . r[0] = XMVectorSetW(basis . r[0], 0.0f);
            basis . r[1] = XMVectorSetW(basis . r[1], 0.0f);
            basis . r[2] = XMVectorSetW(basis . r[2], 0.0f);
            basis . r[3] = XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f);
            return basis;
            }

        // An orthonormal, right-handed basis with a deterministic sign convention.
        // Its inverse gives the triangular stretch (including shear). Reflections live on Z.
        XMMATRIX orientation(FXMMATRIX affine)
            {
            XMFLOAT3 a, b;
            XMStoreFloat3(&a, affine . r[0]);
            XMStoreFloat3(&b, affine . r[1]);
            const auto length_a = std::hypot(static_cast <double>(a . x), a . y, a . z);
            const auto x        = XMVectorSet(
                                              static_cast <float>(a . x / length_a),
                                              static_cast <float>(a . y / length_a),
                                              static_cast <float>(a . z / length_a),
                                              0.0f
                                             );
            const auto zx       = static_cast <double>(a . y) * b . z - static_cast <double>(a . z) * b . y;
            const auto zy       = static_cast <double>(a . z) * b . x - static_cast <double>(a . x) * b . z;
            const auto zz       = static_cast <double>(a . x) * b . y - static_cast <double>(a . y) * b . x;
            const auto length_z = std::hypot(zx, zy, zz);
            const auto z        = XMVectorSet(
                                              static_cast <float>(zx / length_z),
                                              static_cast <float>(zy / length_z),
                                              static_cast <float>(zz / length_z),
                                              0.0f
                                             );
            const auto y = XMVector3Cross(z, x);
            return {x, y, z, XMVectorSet(0.0f, 0.0f, 0.0f, 1.0f)};
            }

        XMFLOAT3 degrees_from_rotation(FXMMATRIX rotation)
            {
            XMFLOAT4X4 rows;
            XMStoreFloat4x4(&rows, rotation);
            const auto cos_y = std::hypot(rows . _11, rows . _12);
            const auto y     = std::atan2(-rows . _13, cos_y);
            if (cos_y < 0.000001f)
                {
                return {XMConvertToDegrees(std::atan2(-rows . _32, rows . _22)), XMConvertToDegrees(y), 0.0f};
                }
            return {
                    XMConvertToDegrees(std::atan2(rows . _23, rows . _33)),
                    XMConvertToDegrees(y),
                    XMConvertToDegrees(std::atan2(rows . _12, rows . _11))
                    };
            }

        XMMATRIX rotation_from_degrees(XMFLOAT3 angles)
            {
            return XMMatrixRotationX(XMConvertToRadians(angles . x)) *
                   XMMatrixRotationY(XMConvertToRadians(angles . y)) *
                   XMMatrixRotationZ(XMConvertToRadians(angles . z));
            }

        XMMATRIX axis_rotation(unsigned axis, float degrees)
            {
            if (axis > 2U || !std::isfinite(degrees))
                throw std::invalid_argument("A rotation needs a valid axis and finite angle.");
            const auto basis = XMMatrixIdentity();
            return XMMatrixRotationNormal(basis . r[axis], XMConvertToRadians(degrees));
            }

        void set_local_basis(LevelDocument & document, std::size_t row, FXMMATRIX value)
            {
            if (!invertible(value))
                throw std::invalid_argument("The transform must be finite with nonzero scale.");
            auto &     basis    = document . objects[row] . local_basis;
            const auto previous = basis;
            XMStoreFloat4x4(&basis, without_position(value));
            try
                {
                static_cast <void>(SceneTransforms(document));
                }
            catch (...)
                {
                basis = previous;
                throw;
                }
            }

        Bounds bounds_from_center(XMVECTOR center, XMVECTOR extents)
            {
            Bounds bounds;
            XMStoreFloat3(&bounds . min, center - extents);
            XMStoreFloat3(&bounds . max, center + extents);
            return bounds;
            }
        } // namespace

    SceneTransforms::SceneTransforms(const LevelDocument & document) : world_(document . objects . size())
        {
        const auto & objects = document . objects;
        indices_ . reserve(objects . size());
        for (std::size_t row = 0U; row < objects . size(); ++row)
            {
            const auto id = objects[row] . id;
            if (id != 0U && !indices_ . emplace(id, row) . second)
                {
                throw std::invalid_argument(std::format("Duplicate entity ID {}.", id));
                }
            }
        std::vector <std::size_t> parents(objects . size(), root_node);
        for (std::size_t row = 0U; row < objects . size(); ++row)
            {
            if (const auto parent = objects[row] . parent; parent != 0U)
                {
                const auto found = index(parent);
                if (!found)
                    {
                    throw std::invalid_argument(std::format("Entity {} references missing parent {}.", objects[row] . id, parent));
                    }
                parents[row] = *found;
                }
            }

        // Follow each unevaluated chain once so file order and hierarchy depth are independent.
        enum class State : unsigned char { Pending, Visiting, Evaluated };
        std::vector <State>       states(objects . size(), State::Pending);
        std::vector <std::size_t> chain;
        for (std::size_t row = 0U; row < objects . size(); ++row)
            {
            auto cursor = row;
            while (cursor != root_node && states[cursor] == State::Pending)
                {
                states[cursor] = State::Visiting;
                chain . push_back(cursor);
                cursor = parents[cursor];
                }
            if (cursor != root_node && states[cursor] == State::Visiting)
                {
                throw std::invalid_argument(std::format("Entity {} is part of a hierarchy cycle.", objects[cursor] . id));
                }
            while (!chain . empty())
                {
                cursor = chain . back();
                chain . pop_back();
                auto transform = local_transform(objects[cursor]);
                if (parents[cursor] != root_node)
                    {
                    transform *= world(parents[cursor]);
                    }
                if (!invertible(transform))
                    {
                    throw std::invalid_argument(std::format("Entity {} must have a finite, invertible transform.", objects[cursor] . id));
                    }
                XMStoreFloat4x4(&world_[cursor], transform);
                states[cursor] = State::Evaluated;
                }
            }
        }

    std::optional <std::size_t> SceneTransforms::index(EntityId id) const
        {
        const auto found = indices_ . find(id);
        if (found == indices_ . end())
            {
            return std::nullopt;
            }
        return found -> second;
        }

    XMMATRIX SceneTransforms::world(std::size_t index) const
        {
        return XMLoadFloat4x4(&world_ . at(index));
        }

    XMFLOAT3 SceneTransforms::position(std::size_t index) const
        {
        const auto & transform = world_ . at(index);
        return {transform . _41, transform . _42, transform . _43};
        }

    void reparent(LevelDocument & document, EntityId entity, EntityId parent)
        {
        const SceneTransforms transforms(document);
        const auto            row    = entity_index(transforms, entity);
        auto &                object = document . objects[row];
        if (object . parent == parent)
            {
            return;
            }
        for (auto cursor = parent; cursor != 0U;)
            {
            if (cursor == entity)
                {
                throw std::invalid_argument("An entity cannot be parented to itself or one of its descendants.");
                }
            cursor = document . objects[entity_index(transforms, cursor)] . parent;
            }

        const auto local = transforms . world(row) * XMMatrixInverse(nullptr, parent_world(transforms, parent));
        if (!invertible(local))
            {
            throw std::invalid_argument("The new parent cannot represent the entity's world transform.");
            }
        store_local_transform(object, local);
        object . parent = parent;
        }

    void remove_entity(LevelDocument & document, EntityId entity)
        {
        const SceneTransforms                             transforms(document);
        const auto                                        row     = entity_index(transforms, entity);
        const auto                                        parent  = document . objects[row] . parent;
        const auto                                        removed = local_transform(document . objects[row]);
        std::vector <std::pair <std::size_t, XMFLOAT4X4>> children;
        for (std::size_t index = 0U; index < document . objects . size(); ++index)
            {
            const auto & object = document . objects[index];
            if (object . parent == entity)
                {
                const auto promoted = local_transform(object) * removed;
                if (!invertible(promoted))
                    {
                    throw std::invalid_argument("The removed entity's child cannot be promoted with its world transform.");
                    }
                XMStoreFloat4x4(&children . emplace_back(index, XMFLOAT4X4{}) . second, promoted);
                }
            }
        for (const auto & [index, local] : children)
            {
            auto & object = document . objects[index];
            store_local_transform(object, XMLoadFloat4x4(&local));
            object . parent = parent;
            }
        document . objects . erase(document . objects . begin() + static_cast <std::ptrdiff_t>(row));
        if (document . active_camera == entity)
            document . active_camera = 0U;
        if (document . active_environment == entity)
            document . active_environment = 0U;
        if (document . active_sun == entity)
            document . active_sun = 0U;
        }

    void set_world_position(LevelDocument & document, EntityId entity, XMFLOAT3 position)
        {
        const SceneTransforms transforms(document);
        auto &                object = document . objects[entity_index(transforms, entity)];
        const auto            local  = XMVector3TransformCoord(
                                                               XMLoadFloat3(&position),
                                                               XMMatrixInverse(nullptr, parent_world(transforms, object . parent))
                                                              );
        XMFLOAT3 next;
        XMStoreFloat3(&next, local);
        if (!std::isfinite(next . x) || !std::isfinite(next . y) || !std::isfinite(next . z))
            {
            throw std::invalid_argument("The requested world position is outside the scene transform range.");
            }
        object . position = next;
        }

    TransformValues local_transform_values(const SceneObject & object)
        {
        const auto local    = XMLoadFloat4x4(&object . local_basis);
        const auto rotation = orientation(local);
        const auto length   = [&](unsigned row)
            {
            return XMVectorGetX(XMVector3Dot(local . r[row], rotation . r[row]));
            };
        return {degrees_from_rotation(rotation), {length(0U), length(1U), length(2U)}};
        }

    bool set_local_rotation_axis(LevelDocument & document, EntityId entity, unsigned axis, float degrees)
        {
        if (axis > 2U || !std::isfinite(degrees))
            throw std::invalid_argument("Enter a finite angle in degrees.");
        const SceneTransforms transforms(document);
        const auto            row       = entity_index(transforms, entity);
        const auto            basis     = XMLoadFloat4x4(&document . objects[row] . local_basis);
        const auto            rotation  = orientation(basis);
        auto                  [x, y, z] = degrees_from_rotation(rotation);
        auto &                angle     = axis == 0U ? x : axis == 1U ? y : z;
        const auto            delta     = std::remainder(degrees - angle, 360.f);
        if (std::abs(delta) < 0.00001f)
            return false;
        angle              += delta;
        const auto stretch = basis * XMMatrixTranspose(rotation);
        set_local_basis(document, row, stretch * rotation_from_degrees({x, y, z}));
        return true;
        }

    bool set_local_scale_axis(LevelDocument & document, EntityId entity, unsigned axis, float scale)
        {
        if (axis > 2U || !std::isfinite(scale) || scale == 0.0f || (axis < 2U && scale < 0.0f))
            {
            throw std::invalid_argument("Scale must be nonzero. Use negative Z scale to mirror the entity.");
            }
        const SceneTransforms transforms(document);
        const auto            row      = entity_index(transforms, entity);
        auto                  basis    = XMLoadFloat4x4(&document . objects[row] . local_basis);
        const auto            previous = XMVectorGetX(XMVector3Dot(basis . r[axis], orientation(basis) . r[axis]));
        if (scale == previous)
            return false;
        basis . r[axis] *= scale / previous;
        set_local_basis(document, row, basis);
        return true;
        }

    void rotate_entity(LevelDocument & document, EntityId entity, unsigned axis, float degrees, TransformSpace space)
        {
        const auto            delta = axis_rotation(axis, degrees);
        const SceneTransforms transforms(document);
        const auto            row    = entity_index(transforms, entity);
        const auto &          object = document . objects[row];
        if (space == TransformSpace::World)
            {
            const auto parent = without_position(parent_world(transforms, object . parent));
            set_local_basis(document, row, without_position(transforms . world(row)) * delta * XMMatrixInverse(nullptr, parent));
            }
        else
            {
            const auto basis    = XMLoadFloat4x4(&object . local_basis);
            const auto rotation = orientation(basis);
            set_local_basis(document, row, basis * XMMatrixTranspose(rotation) * delta * rotation);
            }
        }

    void scale_entity(LevelDocument & document, EntityId entity, XMFLOAT3 factors, TransformSpace space)
        {
        const auto            delta = XMMatrixScalingFromVector(XMLoadFloat3(&factors));
        const SceneTransforms transforms(document);
        const auto            row    = entity_index(transforms, entity);
        const auto &          object = document . objects[row];
        if (space == TransformSpace::World)
            {
            const auto parent = without_position(parent_world(transforms, object . parent));
            set_local_basis(document, row, without_position(transforms . world(row)) * delta * XMMatrixInverse(nullptr, parent));
            }
        else
            {
            set_local_basis(document, row, delta * XMLoadFloat4x4(&object . local_basis));
            }
        }

    XMMATRIX transform_orientation(FXMMATRIX affine)
        {
        return orientation(affine);
        }

    XMMATRIX geometry_transform(const StaticMeshComponent & component, FXMMATRIX node_world)
        {
        return XMLoadFloat4x4(&component . basis) * XMMatrixScalingFromVector(XMLoadFloat3(&component . scale)) * node_world;
        }

    XMMATRIX geometry_transform(const SceneObject & object, FXMMATRIX node_world)
        {
        return object . components . static_mesh ? geometry_transform(*object . components . static_mesh, node_world) : node_world;
        }

    namespace
        {
        Bounds cylinder_bounds(FXMMATRIX transform)
            {
            const auto center  = transform . r[3] + transform . r[1] * 0.5f;
            const auto extents = XMVectorSqrt(transform . r[0] * transform . r[0] + transform . r[2] * transform . r[2]) +
                                 XMVectorAbs(transform . r[1]) * 0.5f;
            return bounds_from_center(center, extents);
            }
        } // namespace

    Bounds mesh_bounds(const assets::MeshAsset & mesh, FXMMATRIX transform, bool cylindrical_bounds)
        {
        if (cylindrical_bounds)
            return cylinder_bounds(transform);
        const auto minimum = XMLoadFloat3(&mesh . min);
        const auto maximum = XMLoadFloat3(&mesh . max);
        const auto center  = minimum * .5f + maximum * .5f;
        const auto half    = maximum * .5f - minimum * .5f;
        const auto extents = XMVectorAbs(transform . r[0]) * XMVectorGetX(half) +
                             XMVectorAbs(transform . r[1]) * XMVectorGetY(half) +
                             XMVectorAbs(transform . r[2]) * XMVectorGetZ(half);
        return bounds_from_center(XMVector3TransformCoord(center, transform), extents);
        }
    } // namespace tajs::scene
