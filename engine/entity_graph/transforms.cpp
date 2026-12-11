#include "engine/entity_graph/entity_graph.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <format>
#include <limits>
#include <stdexcept>
#include <utility>

namespace tajs::scene {
struct TransformSnapshot {
    std::unordered_map<EntityId, std::size_t> indices;
    std::vector<DirectX::XMFLOAT4X4>          world;
};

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

XMMATRIX local_transform(TransformComponent const& object, EntityId id) {
    auto const& basis = object.local_basis;
    if (basis._14 != 0.0F || basis._24 != 0.0F || basis._34 != 0.0F || basis._41 != 0.0F || basis._42 != 0.0F || basis._43 != 0.0F ||
        basis._44 != 1.0F) {
        throw std::invalid_argument(std::format("Entity {} must have an affine local basis without translation.", id));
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

void store_local_transform(TransformComponent& object, FXMMATRIX local) {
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

XMFLOAT3 rotation_degrees(TransformComponent const& object, FXMMATRIX rotation) {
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

void set_local_basis(EntityWorld& document, EntityId const entity, FXMMATRIX value, std::optional<XMFLOAT3> authored_rotation = {}) {
    if (!invertible(value)) {
        throw std::invalid_argument("The transform must be finite with nonzero scale.");
    }
    auto next = document.get<TransformComponent>(entity);
    XMStoreFloat4x4(&next.local_basis, without_position(value));
    next.authored_rotation_degrees = authored_rotation;
    static_cast<void>(EntityTransforms(document, entity, next, document.get<ParentComponent>(entity).entity));
    document.set<TransformComponent>(entity, next);
}

} // namespace

std::shared_ptr<TransformSnapshot const> TransformSystem::evaluate(EntityWorld const& world) {
    auto const& registry = world.registry();
    if (!snapshot_ || registry.structure_changed_since(cursor_) || registry.changed_since<TransformComponent>(cursor_) ||
        registry.changed_since<ParentComponent>(cursor_)) {
        EntityTransforms evaluated(world, 0, TransformComponent{}, 0);
        snapshot_ = evaluated.snapshot_;
        cursor_ = registry.cursor();
        ++evaluations_;
    }
    return snapshot_;
}

EntityTransforms::EntityTransforms(EntityWorld const& document, TransformValidation const validation)
    : snapshot_(validation == TransformValidation::Invertible
                    ? document.transforms_.evaluate(document)
                    : EntityTransforms(document, 0, TransformComponent{}, 0, validation).snapshot_) {}

EntityTransforms::EntityTransforms(EntityWorld const& document, EntityId const edited, TransformComponent const& proposed,
                                   EntityId const proposed_parent, TransformValidation const validation) {
    auto snapshot = std::make_shared<TransformSnapshot>();
    snapshot->world.resize(document.size());
    snapshot_ = snapshot;
    auto const entities = document.entities();
    if (edited != 0 && !document.contains(edited)) {
        throw std::invalid_argument(std::format("Entity {} does not exist.", edited));
    }
    snapshot->indices.reserve(entities.size());
    for (std::size_t row = 0; row < entities.size(); ++row) {
        snapshot->indices.emplace(entities[row], row);
    }
    std::vector<std::size_t> parents(entities.size(), root_node);
    for (std::size_t row = 0; row < entities.size(); ++row) {
        auto const id = entities[row];
        if (auto const parent = id == edited ? proposed_parent : document.get<ParentComponent>(id).entity; parent != 0) {
            auto const found = index(parent);
            if (!found) {
                throw std::invalid_argument(std::format("Entity {} references missing parent {}.", id, parent));
            }
            parents[row] = *found;
        }
    }

    // Follow each unevaluated chain once. Parent order and hierarchy depth are
    // independent of pool packing and document order, without recursive traversal.
    enum class State : unsigned char { Pending, Visiting, Evaluated };
    std::vector<State>       states(entities.size(), State::Pending);
    std::vector<std::size_t> chain;
    for (std::size_t row = 0; row < entities.size(); ++row) {
        auto cursor = row;
        while (cursor != root_node && states[cursor] == State::Pending) {
            states[cursor] = State::Visiting;
            chain.push_back(cursor);
            cursor = parents[cursor];
        }
        if (cursor != root_node && states[cursor] == State::Visiting) {
            throw std::invalid_argument(std::format("Entity {} is part of a hierarchy cycle.", entities[cursor]));
        }
        while (!chain.empty()) {
            cursor = chain.back();
            chain.pop_back();
            auto const  id = entities[cursor];
            auto const& component = id == edited ? proposed : document.get<TransformComponent>(id);
            auto        transform = local_transform(component, id);
            if (parents[cursor] != root_node) {
                transform *= world(parents[cursor]);
            }
            if (XMMatrixIsNaN(transform) || XMMatrixIsInfinite(transform) ||
                (validation == TransformValidation::Invertible && !invertible(transform))) {
                throw std::invalid_argument(std::format("Entity {} must have a finite{} transform.", id,
                                                        validation == TransformValidation::Invertible ? ", invertible" : " affine"));
            }
            XMStoreFloat4x4(&snapshot->world[cursor], transform);
            states[cursor] = State::Evaluated;
        }
    }
}

std::optional<std::size_t> EntityTransforms::index(EntityId const id) const {
    auto const found = snapshot_->indices.find(id);
    if (found == snapshot_->indices.end()) {
        return std::nullopt;
    }
    return found->second;
}

XMMATRIX EntityTransforms::world(std::size_t const index) const { return XMLoadFloat4x4(&snapshot_->world.at(index)); }

XMFLOAT3 EntityTransforms::position(std::size_t const index) const {
    auto const& transform = snapshot_->world.at(index);
    return {transform._41, transform._42, transform._43};
}

void reparent(EntityWorld& document, EntityId const entity, EntityId const parent) {
    EntityTransforms const transforms(document);
    auto const             row = entity_index(transforms, entity);
    if (document.get<ParentComponent>(entity).entity == parent) {
        return;
    }
    for (auto cursor = parent; cursor != 0;) {
        if (cursor == entity) {
            throw std::invalid_argument("An entity cannot be parented to itself or one of its descendants.");
        }
        static_cast<void>(entity_index(transforms, cursor));
        cursor = document.get<ParentComponent>(cursor).entity;
    }
    auto const local = transforms.world(row) * XMMatrixInverse(nullptr, parent_world(transforms, parent));
    if (!invertible(local)) {
        throw std::invalid_argument("The new parent cannot represent the entity's world transform.");
    }
    auto next = document.get<TransformComponent>(entity);
    store_local_transform(next, local);
    static_cast<void>(EntityTransforms(document, entity, next, parent));
    auto value = document.record(entity);
    if (value.components.static_mesh) {
        value.components.static_mesh->anchor_height_m.reset();
    }
    value.parent = parent;
    value.position = next.position;
    value.local_basis = next.local_basis;
    value.authored_rotation_degrees = next.authored_rotation_degrees;
    document.replace(std::move(value));
}

void remove_entity(EntityWorld& document, EntityId const entity) {
    EntityTransforms const transforms(document);
    static_cast<void>(entity_index(transforms, entity));
    auto const                                           parent = document.get<ParentComponent>(entity).entity;
    auto const                                           removed = local_transform(document.get<TransformComponent>(entity), entity);
    std::vector<std::pair<EntityId, TransformComponent>> children;
    document.each<TransformComponent, ParentComponent>(
        [&](EntityId id, TransformComponent const& transform, ParentComponent const& relation) {
            if (relation.entity == entity) {
                auto const promoted = local_transform(transform, id) * removed;
                if (!invertible(promoted)) {
                    throw std::invalid_argument("The removed entity's child cannot be promoted with its world transform.");
                }
                auto next = transform;
                store_local_transform(next, promoted);
                children.emplace_back(id, next);
            }
        });
    // All allocations and arithmetic finish first. Erasing may reserve the free list;
    // after it succeeds the required child components can be replaced without allocation.
    document.registry_.ensure_revision_capacity(children.size() * 3 + 1);
    document.erase(entity);
    for (auto const& [id, transform] : children) {
        document.set<TransformComponent>(id, transform);
        document.set<ParentComponent>(id, {parent});
        if (auto const* mesh = document.try_get<StaticMeshComponent>(id); mesh && mesh->anchor_height_m) {
            document.patch<StaticMeshComponent>(id, [](auto& value) { value.anchor_height_m.reset(); });
        }
    }
}

void set_world_position(EntityWorld& document, EntityId const entity, XMFLOAT3 position) {
    EntityTransforms const transforms(document);
    static_cast<void>(entity_index(transforms, entity));
    auto const parent = document.get<ParentComponent>(entity).entity;
    auto const local = XMVector3TransformCoord(XMLoadFloat3(&position), XMMatrixInverse(nullptr, parent_world(transforms, parent)));
    auto       next = document.get<TransformComponent>(entity);
    XMStoreFloat3(&next.position, local);
    if (!std::isfinite(next.position.x) || !std::isfinite(next.position.y) || !std::isfinite(next.position.z)) {
        throw std::invalid_argument("The requested world position is outside the scene transform range.");
    }
    static_cast<void>(EntityTransforms(document, entity, next, parent));
    document.set<TransformComponent>(entity, next);
}

void set_world_view(EntityWorld& document, EntityId const entity, Camera const& view) {
    EntityTransforms const transforms(document);
    auto const             row = entity_index(transforms, entity);
    auto const             parent = document.get<ParentComponent>(entity).entity;
    auto const             current = transforms.world(row);
    auto const             desired = without_position(XMMatrixInverse(nullptr, view.view()));
    auto                   next = without_position(current) * XMMatrixTranspose(transform_orientation(current)) * desired;
    next.r[3] = XMVectorSetW(XMLoadFloat3(&view.position), 1.0F);
    auto const local = next * XMMatrixInverse(nullptr, parent_world(transforms, parent));
    auto       component = document.get<TransformComponent>(entity);
    store_local_transform(component, local);
    static_cast<void>(EntityTransforms(document, entity, component, parent));
    document.set<TransformComponent>(entity, component);
}

TransformValues local_transform_values(TransformComponent const& object) {
    auto const local = XMLoadFloat4x4(&object.local_basis);
    auto const rotation = orientation(local);
    auto const length = [&](unsigned const row) { return XMVectorGetX(XMVector3Dot(local.r[row], rotation.r[row])); };
    return {.rotation_degrees = rotation_degrees(object, rotation), .scale = {length(0U), length(1U), length(2U)}};
}

TransformValues local_transform_values(EntityRecord const& object) {
    return local_transform_values(TransformComponent{object.position, object.local_basis, object.authored_rotation_degrees});
}

bool set_local_rotation_axis(EntityWorld& document, EntityId const entity, unsigned const axis, float const degrees) {
    if (axis > 2U || !std::isfinite(degrees)) {
        throw std::invalid_argument("Enter a finite angle in degrees.");
    }
    auto const& object = document.get<TransformComponent>(entity);
    auto const  basis = XMLoadFloat4x4(&object.local_basis);
    auto const  rotation = orientation(basis);
    auto [x, y, z] = rotation_degrees(object, rotation);
    auto&      angle = axis == 0U ? x : axis == 1U ? y : z;
    auto const wrapped = std::remainder(degrees, 360.F);
    if (std::remainder(wrapped - angle, 360.F) == 0.0F) {
        return false;
    }
    angle = wrapped != 0.0F ? wrapped : 0.0F;
    auto stretch = basis * XMMatrixTranspose(rotation);
    // The decomposition is lower triangular. Discard roundoff before recomposing.
    stretch.r[0] = XMVectorSet(XMVectorGetX(stretch.r[0]), 0.0F, 0.0F, 0.0F);
    stretch.r[1] = XMVectorSetZ(stretch.r[1], 0.0F);
    XMFLOAT3 const authored{x, y, z};
    set_local_basis(document, entity, stretch * rotation_from_degrees(authored), authored);
    return true;
}

bool set_local_scale_axis(EntityWorld& document, EntityId const entity, unsigned const axis, float const scale) {
    if (axis > 2U || !std::isfinite(scale) || scale == 0.0F || (axis < 2U && scale < 0.0F)) {
        throw std::invalid_argument("Scale must be nonzero. Use negative Z scale to mirror the entity.");
    }
    auto const& object = document.get<TransformComponent>(entity);
    auto        basis = XMLoadFloat4x4(&object.local_basis);
    auto const  previous = XMVectorGetX(XMVector3Dot(basis.r[axis], orientation(basis).r[axis]));
    if (scale == previous) {
        return false;
    }
    basis.r[axis] *= scale / previous;
    set_local_basis(document, entity, basis, object.authored_rotation_degrees);
    return true;
}

void rotate_entity(EntityWorld& document, EntityId const entity, unsigned const axis, float const degrees, TransformSpace space) {
    auto const             delta = axis_rotation(axis, degrees);
    EntityTransforms const transforms(document);
    auto const             row = entity_index(transforms, entity);
    auto const&            object = document.get<TransformComponent>(entity);
    if (space == TransformSpace::World) {
        auto const parent = without_position(parent_world(transforms, document.get<ParentComponent>(entity).entity));
        set_local_basis(document, entity, without_position(transforms.world(row)) * delta * XMMatrixInverse(nullptr, parent));
    } else {
        auto const basis = XMLoadFloat4x4(&object.local_basis);
        auto const rotation = orientation(basis);
        set_local_basis(document, entity, basis * XMMatrixTranspose(rotation) * delta * rotation);
    }
}

void scale_entity(EntityWorld& document, EntityId const entity, XMFLOAT3 factors, TransformSpace space) {
    auto const             delta = XMMatrixScalingFromVector(XMLoadFloat3(&factors));
    EntityTransforms const transforms(document);
    auto const             row = entity_index(transforms, entity);
    auto const&            object = document.get<TransformComponent>(entity);
    if (space == TransformSpace::World) {
        auto const parent = without_position(parent_world(transforms, document.get<ParentComponent>(entity).entity));
        set_local_basis(document, entity, without_position(transforms.world(row)) * delta * XMMatrixInverse(nullptr, parent));
    } else {
        set_local_basis(document, entity, delta * XMLoadFloat4x4(&object.local_basis));
    }
}

XMMATRIX transform_orientation(FXMMATRIX affine) { return orientation(affine); }

XMMATRIX direction_orientation(FXMMATRIX affine) {
    if (XMMatrixIsNaN(affine) || XMMatrixIsInfinite(affine)) {
        throw std::invalid_argument("An optical orientation needs a finite transform.");
    }
    auto const normalized = [](FXMVECTOR vector) {
        auto const  absolute = XMVectorAbs(vector);
        float const maximum = std::max({XMVectorGetX(absolute), XMVectorGetY(absolute), XMVectorGetZ(absolute)});
        return maximum == 0 ? XMVectorZero() : XMVector3Normalize(vector / maximum);
    };
    auto const nonzero = [](FXMVECTOR vector) { return XMVectorGetX(XMVector3LengthSq(vector)) > 0; };
    auto const perpendicular = [&](FXMVECTOR vector) {
        auto const axis = std::abs(XMVectorGetZ(vector)) < .9F ? XMVectorSet(0, 0, 1, 0) : XMVectorSet(0, 1, 0, 0);
        return normalized(axis - vector * XMVector3Dot(axis, vector));
    };
    auto const original_x = normalized(affine.r[0]);
    auto const original_y = normalized(affine.r[1]);
    auto       z = normalized(affine.r[2]);
    if (!nonzero(z)) {
        z = normalized(XMVector3Cross(original_x, original_y));
        if (!nonzero(z)) {
            z = nonzero(original_x) ? perpendicular(original_x) : nonzero(original_y) ? perpendicular(original_y) : XMVectorSet(0, 0, 1, 0);
        }
    }
    auto x = normalized(original_x - z * XMVector3Dot(original_x, z));
    if (!nonzero(x)) {
        x = normalized(XMVector3Cross(original_y, z));
        if (!nonzero(x)) {
            auto const up = std::abs(XMVectorGetY(z)) < .9F ? XMVectorSet(0, 1, 0, 0) : XMVectorSet(1, 0, 0, 0);
            x = normalized(XMVector3Cross(up, z));
        }
    }
    return {x, XMVector3Cross(z, x), z, XMVectorSet(0, 0, 0, 1)};
}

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
