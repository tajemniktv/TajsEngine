#include "engine/scene/document.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::scene {
namespace {
using namespace DirectX;

constexpr std::size_t root_node = std::numeric_limits<std::size_t>::max();

bool invertible(FXMMATRIX transform) {
    if (XMMatrixIsNaN(transform) || XMMatrixIsInfinite(transform)) {
        return false;
    }
    const float determinant = XMVectorGetX(XMMatrixDeterminant(transform));
    return std::isfinite(determinant) && determinant != 0.0f;
}

XMMATRIX local_transform(const SceneObject &object) {
    const auto &basis = object.local_basis;
    if (basis._14 != 0 || basis._24 != 0 || basis._34 != 0 ||
        basis._41 != 0 || basis._42 != 0 || basis._43 != 0 || basis._44 != 1) {
        throw std::invalid_argument(std::format("Entity {} must have an affine local basis without translation.", object.id));
    }
    auto transform = XMLoadFloat4x4(&basis);
    transform.r[3] = XMVectorSetW(XMLoadFloat3(&object.position), 1);
    return transform;
}

XMMATRIX parent_world(const SceneTransforms &transforms, EntityId parent) {
    if (parent == 0) {
        return XMMatrixIdentity();
    }
    const auto index = transforms.index(parent);
    if (!index) {
        throw std::invalid_argument(std::format("Parent entity {} does not exist.", parent));
    }
    return transforms.world(*index);
}

void store_local_transform(SceneObject &object, FXMMATRIX local) {
    XMStoreFloat3(&object.position, local.r[3]);
    auto basis = local;
    basis.r[0] = XMVectorSetW(basis.r[0], 0);
    basis.r[1] = XMVectorSetW(basis.r[1], 0);
    basis.r[2] = XMVectorSetW(basis.r[2], 0);
    basis.r[3] = XMVectorSet(0, 0, 0, 1);
    XMStoreFloat4x4(&object.local_basis, basis);
}

std::size_t entity_index(const SceneTransforms &transforms, EntityId entity) {
    const auto index = transforms.index(entity);
    if (!index) {
        throw std::invalid_argument(std::format("Entity {} does not exist.", entity));
    }
    return *index;
}

Bounds bounds_from_center(XMVECTOR center, XMVECTOR extents) {
    Bounds bounds;
    XMStoreFloat3(&bounds.min, center - extents);
    XMStoreFloat3(&bounds.max, center + extents);
    return bounds;
}
} // namespace

SceneTransforms::SceneTransforms(const SceneDocument &document) : world_(document.objects.size()) {
    const auto &objects = document.objects;
    indices_.reserve(objects.size());
    for (std::size_t row = 0; row < objects.size(); ++row) {
        const auto id = objects[row].id;
        if (id != 0 && !indices_.emplace(id, row).second) {
            throw std::invalid_argument(std::format("Duplicate entity ID {}.", id));
        }
    }
    std::vector<std::size_t> parents(objects.size(), root_node);
    for (std::size_t row = 0; row < objects.size(); ++row) {
        if (const auto parent = objects[row].parent; parent != 0) {
            const auto found = index(parent);
            if (!found) {
                throw std::invalid_argument(std::format("Entity {} references missing parent {}.", objects[row].id, parent));
            }
            parents[row] = *found;
        }
    }

    // Follow each unevaluated chain once so file order and hierarchy depth are independent.
    enum class State : unsigned char { Pending, Visiting, Evaluated };
    std::vector<State> states(objects.size(), State::Pending);
    std::vector<std::size_t> chain;
    for (std::size_t row = 0; row < objects.size(); ++row) {
        auto cursor = row;
        while (cursor != root_node && states[cursor] == State::Pending) {
            states[cursor] = State::Visiting;
            chain.push_back(cursor);
            cursor = parents[cursor];
        }
        if (cursor != root_node && states[cursor] == State::Visiting) {
            throw std::invalid_argument(std::format("Entity {} is part of a hierarchy cycle.", objects[cursor].id));
        }
        while (!chain.empty()) {
            cursor = chain.back();
            chain.pop_back();
            auto transform = local_transform(objects[cursor]);
            if (parents[cursor] != root_node) {
                transform *= world(parents[cursor]);
            }
            if (!invertible(transform)) {
                throw std::invalid_argument(std::format("Entity {} must have a finite, invertible transform.", objects[cursor].id));
            }
            XMStoreFloat4x4(&world_[cursor], transform);
            states[cursor] = State::Evaluated;
        }
    }
}

std::optional<std::size_t> SceneTransforms::index(EntityId id) const {
    const auto found = indices_.find(id);
    if (found == indices_.end()) {
        return std::nullopt;
    }
    return found->second;
}

XMMATRIX SceneTransforms::world(std::size_t index) const {
    return XMLoadFloat4x4(&world_.at(index));
}

XMFLOAT3 SceneTransforms::position(std::size_t index) const {
    const auto &transform = world_.at(index);
    return {transform._41, transform._42, transform._43};
}

void reparent(SceneDocument &document, EntityId entity, EntityId parent) {
    const SceneTransforms transforms(document);
    const auto row = entity_index(transforms, entity);
    auto &object = document.objects[row];
    if (object.parent == parent) {
        return;
    }
    for (auto cursor = parent; cursor != 0;) {
        if (cursor == entity) {
            throw std::invalid_argument("An entity cannot be parented to itself or one of its descendants.");
        }
        cursor = document.objects[entity_index(transforms, cursor)].parent;
    }

    const auto local = transforms.world(row) * XMMatrixInverse(nullptr, parent_world(transforms, parent));
    if (!invertible(local)) {
        throw std::invalid_argument("The new parent cannot represent the entity's world transform.");
    }
    store_local_transform(object, local);
    object.parent = parent;
}

void remove_entity(SceneDocument &document, EntityId entity) {
    const SceneTransforms transforms(document);
    const auto row = entity_index(transforms, entity);
    const auto parent = document.objects[row].parent;
    const auto removed = local_transform(document.objects[row]);
    std::vector<std::pair<std::size_t, XMFLOAT4X4>> children;
    for (std::size_t index = 0; index < document.objects.size(); ++index) {
        const auto &object = document.objects[index];
        if (object.parent == entity) {
            const auto promoted = local_transform(object) * removed;
            if (!invertible(promoted)) {
                throw std::invalid_argument("The removed entity's child cannot be promoted with its world transform.");
            }
            XMStoreFloat4x4(&children.emplace_back(index, XMFLOAT4X4{}).second, promoted);
        }
    }
    for (const auto &[index, local] : children) {
        auto &object = document.objects[index];
        store_local_transform(object, XMLoadFloat4x4(&local));
        object.parent = parent;
    }
    document.objects.erase(document.objects.begin() + static_cast<std::ptrdiff_t>(row));
    if (document.active_camera == entity) document.active_camera = 0;
    if (document.active_environment == entity) document.active_environment = 0;
    if (document.active_sun == entity) document.active_sun = 0;
}

void set_world_position(SceneDocument &document, EntityId entity, XMFLOAT3 position) {
    const SceneTransforms transforms(document);
    auto &object = document.objects[entity_index(transforms, entity)];
    const auto local = XMVector3TransformCoord(XMLoadFloat3(&position),
                                                XMMatrixInverse(nullptr, parent_world(transforms, object.parent)));
    XMFLOAT3 next;
    XMStoreFloat3(&next, local);
    if (!std::isfinite(next.x) || !std::isfinite(next.y) || !std::isfinite(next.z)) {
        throw std::invalid_argument("The requested world position is outside the scene transform range.");
    }
    object.position = next;
}

XMMATRIX geometry_transform(const SceneObject &object, FXMMATRIX node_world) {
    const auto scale = object.size;
    if (object.shape == Shape::Mesh) {
        return XMLoadFloat4x4(&object.mesh_basis) * XMMatrixScalingFromVector(XMLoadFloat3(&scale)) * node_world;
    }
    if (object.shape == Shape::Box || object.shape == Shape::Column) {
        return XMMatrixScaling(scale.x, scale.y, object.shape == Shape::Column ? scale.x : scale.z) * node_world;
    }
    return node_world;
}

XMMATRIX mesh_transform(const SceneObject &object) {
    return geometry_transform(object, local_transform(object));
}

Bounds object_bounds(const SceneObject &object) {
    return object_bounds(object, local_transform(object));
}

namespace {

Bounds cylinder_bounds(FXMMATRIX transform) {
    const auto center = transform.r[3] + transform.r[1] * 0.5f;
    const auto extents = XMVectorSqrt(transform.r[0] * transform.r[0] + transform.r[2] * transform.r[2]) +
                         XMVectorAbs(transform.r[1]) * 0.5f;
    return bounds_from_center(center, extents);
}

} // namespace

Bounds mesh_bounds(const assets::MeshAsset &mesh, FXMMATRIX transform, bool cylindrical_bounds) {
    if (cylindrical_bounds) return cylinder_bounds(transform);
    const auto minimum = XMLoadFloat3(&mesh.min);
    const auto maximum = XMLoadFloat3(&mesh.max);
    const auto center = minimum * .5f + maximum * .5f;
    const auto half = maximum * .5f - minimum * .5f;
    const auto extents = XMVectorAbs(transform.r[0]) * XMVectorGetX(half) +
                         XMVectorAbs(transform.r[1]) * XMVectorGetY(half) +
                         XMVectorAbs(transform.r[2]) * XMVectorGetZ(half);
    return bounds_from_center(XMVector3TransformCoord(center, transform), extents);
}

Bounds object_bounds(const SceneObject &object, FXMMATRIX node_world) {
    if (!has_geometry(object.shape)) {
        return bounds_from_center(node_world.r[3], XMVectorReplicate(local_light_marker_radius));
    }
    const auto transform = geometry_transform(object, node_world);
    if (object.shape == Shape::Column) return cylinder_bounds(transform);
    if (object.resolved_primitives && !object.resolved_primitives->empty()) {
        auto primitive = object.resolved_primitives->begin();
        auto combined = mesh_bounds(*primitive->mesh, transform, primitive->cylindrical_bounds);
        for (++primitive; primitive != object.resolved_primitives->end(); ++primitive) {
            const auto bounds = mesh_bounds(*primitive->mesh, transform, primitive->cylindrical_bounds);
            XMStoreFloat3(&combined.min, XMVectorMin(XMLoadFloat3(&combined.min), XMLoadFloat3(&bounds.min)));
            XMStoreFloat3(&combined.max, XMVectorMax(XMLoadFloat3(&combined.max), XMLoadFloat3(&bounds.max)));
        }
        return combined;
    }
    if (object.shape == Shape::Mesh) {
        if (!object.mesh) {
            throw std::invalid_argument("A mesh instance requires geometry bounds.");
        }
        return mesh_bounds(*object.mesh, transform);
    }
    const auto extents = (XMVectorAbs(transform.r[0]) + XMVectorAbs(transform.r[1]) + XMVectorAbs(transform.r[2])) * .5f;
    return bounds_from_center(transform.r[3], extents);
}

} // namespace tajs::scene
