#include "engine/entity_graph/entity_graph.h"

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
    float const determinant = XMVectorGetX(XMMatrixDeterminant(transform));
    return std::isfinite(determinant) && determinant != 0.0F;
}

XMMATRIX local_transform(EntityRecord const& object) {
    auto const& basis = object.local_basis;
    if (basis._14 != 0.0F || basis._24 != 0.0F || basis._34 != 0.0F || basis._41 != 0.0F || basis._42 != 0.0F || basis._43 != 0.0F ||
        basis._44 != 1.0F) {
        throw std::invalid_argument(std::format("Entity {} must have an affine local basis without translation.", object.id));
    }
    auto transform = XMLoadFloat4x4(&basis);
    transform.r[3] = XMVectorSetW(XMLoadFloat3(&object.position), 1.0F);
    return transform;
}

XMMATRIX parent_world(EntityTransforms const& transforms, EntityId parent) {
    if (parent == 0U) {
        return XMMatrixIdentity();
    }
    auto const index = transforms.index(parent);
    if (!index.has_value()) {
        throw std::invalid_argument(std::format("Parent entity {} does not exist.", parent));
    }
    return transforms.world(*index);
}

void store_local_transform(EntityRecord& object, FXMMATRIX local) {
    XMStoreFloat3(&object.position, local.r[3]);
    auto basis = local;
    basis.r[0] = XMVectorSetW(basis.r[0], 0.0F);
    basis.r[1] = XMVectorSetW(basis.r[1], 0.0F);
    basis.r[2] = XMVectorSetW(basis.r[2], 0.0F);
    basis.r[3] = XMVectorSet(0.0F, 0.0F, 0.0F, 1.0F);
    XMStoreFloat4x4(&object.local_basis, basis);
    object.authored_rotation_degrees.reset();
}

std::size_t entity_index(EntityTransforms const& transforms, EntityId entity) {
    auto const index = transforms.index(entity);
    if (!index.has_value()) {
        throw std::invalid_argument(std::format("Entity {} does not exist.", entity));
    }
    return *index;
}

XMMATRIX without_position(FXMMATRIX transform) {
    auto basis = transform;
    basis.r[0] = XMVectorSetW(basis.r[0], 0.0F);
    basis.r[1] = XMVectorSetW(basis.r[1], 0.0F);
    basis.r[2] = XMVectorSetW(basis.r[2], 0.0F);
    basis.r[3] = XMVectorSet(0.0F, 0.0F, 0.0F, 1.0F);
    return basis;
}

// An orthonormal, right-handed basis with a deterministic sign convention.
// Its inverse gives the triangular stretch (including shear). Reflections live on Z.
XMMATRIX orientation(FXMMATRIX affine) {
    XMFLOAT3 a{};
    XMFLOAT3 b{};
    XMStoreFloat3(&a, affine.r[0]);
    XMStoreFloat3(&b, affine.r[1]);
    auto const length_a = std::hypot(static_cast<double>(a.x), a.y, a.z);
    auto const x =
        XMVectorSet(static_cast<float>(a.x / length_a), static_cast<float>(a.y / length_a), static_cast<float>(a.z / length_a), 0.0F);
    auto const zx = static_cast<double>(a.y) * b.z - static_cast<double>(a.z) * b.y;
    auto const zy = static_cast<double>(a.z) * b.x - static_cast<double>(a.x) * b.z;
    auto const zz = static_cast<double>(a.x) * b.y - static_cast<double>(a.y) * b.x;
    auto const length_z = std::hypot(zx, zy, zz);
    auto const z =
        XMVectorSet(static_cast<float>(zx / length_z), static_cast<float>(zy / length_z), static_cast<float>(zz / length_z), 0.0F);
    auto const y = XMVector3Cross(z, x);
    return {x, y, z, XMVectorSet(0.0F, 0.0F, 0.0F, 1.0F)};
}

XMFLOAT3 degrees_from_rotation(FXMMATRIX rotation) {
    XMFLOAT4X4 rows{};
    XMStoreFloat4x4(&rows, rotation);
    auto const cos_y = std::hypot(rows._11, rows._12);
    auto const y = std::atan2(-rows._13, cos_y);
    auto const degrees = [](float radians) {
        auto const value = XMConvertToDegrees(radians);
        return std::abs(value) < 0.00001F ? 0.0F : value;
    };
    if (cos_y < 0.000001F) {
        return {degrees(std::atan2(-rows._32, rows._22)), degrees(y), 0.0F};
    }
    return {degrees(std::atan2(rows._23, rows._33)), degrees(y), degrees(std::atan2(rows._12, rows._11))};
}

XMMATRIX rotation_from_degrees(XMFLOAT3 angles) {
    return XMMatrixRotationX(XMConvertToRadians(angles.x)) * XMMatrixRotationY(XMConvertToRadians(angles.y)) *
           XMMatrixRotationZ(XMConvertToRadians(angles.z));
}

XMFLOAT3 rotation_degrees(EntityRecord const& object, FXMMATRIX rotation) {
    if (auto const& authored = object.authored_rotation_degrees;
        authored && XMVector3InBounds(XMLoadFloat3(&*authored), XMVectorReplicate(180.F))) {
        auto const reconstructed = rotation_from_degrees(*authored);
        auto const tolerance = XMVectorReplicate(0.00001F);
        if (XMVector3NearEqual(reconstructed.r[0], rotation.r[0], tolerance) &&
            XMVector3NearEqual(reconstructed.r[1], rotation.r[1], tolerance)) {
            return *authored;
        }
    }
    return degrees_from_rotation(rotation);
}

XMMATRIX axis_rotation(unsigned const axis, float const degrees) {
    if (axis > 2U || !std::isfinite(degrees)) {
        throw std::invalid_argument("A rotation needs a valid axis and finite angle.");
    }
    auto const basis = XMMatrixIdentity();
    return XMMatrixRotationNormal(basis.r[axis], XMConvertToRadians(degrees));
}

void set_local_basis(EntityGraph& document, std::size_t const row, FXMMATRIX value) {
    if (!invertible(value)) {
        throw std::invalid_argument("The transform must be finite with nonzero scale.");
    }
    auto&      object = document.objects[row];
    auto&      basis = object.local_basis;
    auto const previous = basis;
    XMStoreFloat4x4(&basis, without_position(value));
    try {
        static_cast<void>(EntityTransforms(document));
    } catch (...) {
        basis = previous;
        throw;
    }
    object.authored_rotation_degrees.reset();
}

} // namespace

EntityTransforms::EntityTransforms(EntityGraph const& document) : world_(document.objects.size()) {
    auto const& objects = document.objects;
    indices_.reserve(objects.size());
    for (std::size_t row = 0U; row < objects.size(); ++row) {
        if (auto const id = objects[row].id; id != 0U && !indices_.emplace(id, row).second) {
            throw std::invalid_argument(std::format("Duplicate entity ID {}.", id));
        }
    }
    std::vector<std::size_t> parents(objects.size(), root_node);
    for (std::size_t row = 0U; row < objects.size(); ++row) {
        if (auto const parent = objects[row].parent; parent != 0U) {
            auto const found = index(parent);
            if (!found.has_value()) {
                throw std::invalid_argument(std::format("Entity {} references missing parent {}.", objects[row].id, parent));
            }
            parents[row] = *found;
        }
    }

    // Follow each unevaluated chain once so file order and hierarchy depth are independent.
    enum class State : unsigned char { Pending, Visiting, Evaluated };
    std::vector<State>       states(objects.size(), State::Pending);
    std::vector<std::size_t> chain;
    for (std::size_t row = 0U; row < objects.size(); ++row) {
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

std::optional<std::size_t> EntityTransforms::index(EntityId const id) const {
    auto const found = indices_.find(id);
    if (found == indices_.end()) {
        return std::nullopt;
    }
    return found->second;
}

XMMATRIX EntityTransforms::world(std::size_t const index) const { return XMLoadFloat4x4(&world_.at(index)); }

XMFLOAT3 EntityTransforms::position(std::size_t const index) const {
    auto const& transform = world_.at(index);
    return {transform._41, transform._42, transform._43};
}

void reparent(EntityGraph& document, EntityId const entity, EntityId const parent) {
    EntityTransforms const transforms(document);
    auto const             row = entity_index(transforms, entity);
    auto&                  object = document.objects[row];
    if (object.parent == parent) {
        return;
    }
    for (auto cursor = parent; cursor != 0U;) {
        if (cursor == entity) {
            throw std::invalid_argument("An entity cannot be parented to itself or one of its descendants.");
        }
        cursor = document.objects[entity_index(transforms, cursor)].parent;
    }

    auto const local = transforms.world(row) * XMMatrixInverse(nullptr, parent_world(transforms, parent));
    if (!invertible(local)) {
        throw std::invalid_argument("The new parent cannot represent the entity's world transform.");
    }
    store_local_transform(object, local);
    object.parent = parent;
}

void remove_entity(EntityGraph& document, EntityId const entity) {
    EntityTransforms const                          transforms(document);
    auto const                                      row = entity_index(transforms, entity);
    auto const                                      parent = document.objects[row].parent;
    auto const                                      removed = local_transform(document.objects[row]);
    std::vector<std::pair<std::size_t, XMFLOAT4X4>> children;
    for (std::size_t index = 0U; index < document.objects.size(); ++index) {
        if (auto const& object = document.objects[index]; object.parent == entity) {
            auto const promoted = local_transform(object) * removed;
            if (!invertible(promoted)) {
                throw std::invalid_argument("The removed entity's child cannot be promoted with its world transform.");
            }
            XMStoreFloat4x4(&children.emplace_back(index, XMFLOAT4X4{}).second, promoted);
        }
    }
    for (auto const& [index, local] : children) {
        auto& object = document.objects[index];
        store_local_transform(object, XMLoadFloat4x4(&local));
        object.parent = parent;
    }
    static_cast<void>(document.objects.erase(document.objects.begin() + static_cast<std::ptrdiff_t>(row)));
}

void set_world_position(EntityGraph& document, EntityId const entity, XMFLOAT3 position) {
    EntityTransforms const transforms(document);
    auto&                  object = document.objects[entity_index(transforms, entity)];
    auto const local = XMVector3TransformCoord(XMLoadFloat3(&position), XMMatrixInverse(nullptr, parent_world(transforms, object.parent)));
    XMFLOAT3   next{};
    XMStoreFloat3(&next, local);
    if (!std::isfinite(next.x) || !std::isfinite(next.y) || !std::isfinite(next.z)) {
        throw std::invalid_argument("The requested world position is outside the scene transform range.");
    }
    object.position = next;
}

void set_world_view(EntityGraph& document, EntityId const entity, Camera const& view) {
    EntityTransforms const transforms(document);
    auto const             row = entity_index(transforms, entity);
    auto&                  object = document.objects[row];
    auto const             current = transforms.world(row);
    auto next = without_position(current) * XMMatrixTranspose(forward_rotation(current.r[2])) * forward_rotation(view.forward());
    next.r[3] = XMVectorSetW(XMLoadFloat3(&view.position), 1.0F);
    auto const local = next * XMMatrixInverse(nullptr, parent_world(transforms, object.parent));
    auto const previous = local_transform(object);
    auto const previous_rotation = object.authored_rotation_degrees;
    store_local_transform(object, local);
    try {
        static_cast<void>(EntityTransforms(document));
    } catch (...) {
        store_local_transform(object, previous);
        object.authored_rotation_degrees = previous_rotation;
        throw;
    }
}

TransformValues local_transform_values(EntityRecord const& object) {
    auto const local = XMLoadFloat4x4(&object.local_basis);
    auto const rotation = orientation(local);
    auto const length = [&](unsigned const row) { return XMVectorGetX(XMVector3Dot(local.r[row], rotation.r[row])); };
    return {.rotation_degrees = rotation_degrees(object, rotation), .scale = {length(0U), length(1U), length(2U)}};
}

bool set_local_rotation_axis(EntityGraph& document, EntityId const entity, unsigned const axis, float const degrees) {
    if (axis > 2U || !std::isfinite(degrees)) {
        throw std::invalid_argument("Enter a finite angle in degrees.");
    }
    EntityTransforms const transforms(document);
    auto const             row = entity_index(transforms, entity);
    auto&                  object = document.objects[row];
    auto const             basis = XMLoadFloat4x4(&object.local_basis);
    auto const             rotation = orientation(basis);
    auto [x, y, z] = rotation_degrees(object, rotation);
    auto&      angle = axis == 0U ? x : axis == 1U ? y : z;
    auto const wrapped = std::remainder(degrees, 360.F);
    if (std::remainder(wrapped - angle, 360.F) == 0.0F) {
        return false;
    }
    angle = wrapped != 0.0F ? wrapped : 0.0F;
    auto stretch = basis * XMMatrixTranspose(rotation);
    // The decomposition is lower triangular. Discard roundoff in the upper triangle before recomposing.
    stretch.r[0] = XMVectorSet(XMVectorGetX(stretch.r[0]), 0.0F, 0.0F, 0.0F);
    stretch.r[1] = XMVectorSetZ(stretch.r[1], 0.0F);
    XMFLOAT3 const authored{x, y, z};
    set_local_basis(document, row, stretch * rotation_from_degrees(authored));
    object.authored_rotation_degrees = authored;
    return true;
}

bool set_local_scale_axis(EntityGraph& document, EntityId const entity, unsigned const axis, float const scale) {
    if (axis > 2U || !std::isfinite(scale) || scale == 0.0F || (axis < 2U && scale < 0.0F)) {
        throw std::invalid_argument("Scale must be nonzero. Use negative Z scale to mirror the entity.");
    }
    EntityTransforms const transforms(document);
    auto const             row = entity_index(transforms, entity);
    auto&                  object = document.objects[row];
    auto                   basis = XMLoadFloat4x4(&object.local_basis);
    auto const             previous = XMVectorGetX(XMVector3Dot(basis.r[axis], orientation(basis).r[axis]));
    if (scale == previous) {
        return false;
    }
    basis.r[axis] *= scale / previous;
    auto const authored = object.authored_rotation_degrees;
    set_local_basis(document, row, basis);
    object.authored_rotation_degrees = authored;
    return true;
}

void rotate_entity(EntityGraph& document, EntityId const entity, unsigned const axis, float const degrees, TransformSpace space) {
    auto const             delta = axis_rotation(axis, degrees);
    EntityTransforms const transforms(document);
    auto const             row = entity_index(transforms, entity);
    auto const&            object = document.objects[row];
    if (space == TransformSpace::World) {
        auto const parent = without_position(parent_world(transforms, object.parent));
        set_local_basis(document, row, without_position(transforms.world(row)) * delta * XMMatrixInverse(nullptr, parent));
    } else {
        auto const basis = XMLoadFloat4x4(&object.local_basis);
        auto const rotation = orientation(basis);
        set_local_basis(document, row, basis * XMMatrixTranspose(rotation) * delta * rotation);
    }
}

void scale_entity(EntityGraph& document, EntityId const entity, XMFLOAT3 factors, TransformSpace space) {
    auto const             delta = XMMatrixScalingFromVector(XMLoadFloat3(&factors));
    EntityTransforms const transforms(document);
    auto const             row = entity_index(transforms, entity);
    auto const&            object = document.objects[row];
    if (space == TransformSpace::World) {
        auto const parent = without_position(parent_world(transforms, object.parent));
        set_local_basis(document, row, without_position(transforms.world(row)) * delta * XMMatrixInverse(nullptr, parent));
    } else {
        set_local_basis(document, row, delta * XMLoadFloat4x4(&object.local_basis));
    }
}

XMMATRIX transform_orientation(FXMMATRIX affine) { return orientation(affine); }

XMMATRIX forward_rotation(FXMVECTOR forward) {
    XMFLOAT3 direction{};
    XMStoreFloat3(&direction, forward);
    auto const extent = std::max({std::abs(direction.x), std::abs(direction.y), std::abs(direction.z)});
    if (!std::isfinite(direction.x) || !std::isfinite(direction.y) || !std::isfinite(direction.z) || extent == 0.0F) {
        throw std::invalid_argument("The entity's forward direction must be finite and nonzero.");
    }
    auto const z = XMVector3Normalize(forward / extent);
    auto const up = std::abs(XMVectorGetY(z)) > 0.999F ? XMVectorSet(0.0F, 0.0F, 1.0F, 0.0F) : XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F);
    auto const x = XMVector3Normalize(XMVector3Cross(up, z));
    return {x, XMVector3Cross(z, x), z, XMVectorSet(0.0F, 0.0F, 0.0F, 1.0F)};
}

} // namespace tajs::scene
