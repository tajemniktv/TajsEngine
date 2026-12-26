#include "engine/entity_graph/entity_graph.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <format>
#include <limits>
#include <stdexcept>
#include <unordered_set>
#include <utility>

namespace tajs::scene {
namespace {
using namespace DirectX;

void require_entity(EntityWorld const& document, EntityId id) {
    if (!document.contains(id)) {
        throw std::invalid_argument(std::format("Scene entity {} was not found.", id));
    }
}

bool valid_point(XMFLOAT3 point) { return std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z); }

bool same_point(XMFLOAT3 first, XMFLOAT3 second) { return first.x == second.x && first.y == second.y && first.z == second.z; }

bool same_transform(TransformComponent const& first, TransformComponent const& second) {
    if (!same_point(first.position, second.position) ||
        first.authored_rotation_degrees.has_value() != second.authored_rotation_degrees.has_value() ||
        first.authored_scale.has_value() != second.authored_scale.has_value()) {
        return false;
    }
    if (first.authored_rotation_degrees && !same_point(*first.authored_rotation_degrees, *second.authored_rotation_degrees)) {
        return false;
    }
    if (first.authored_scale && !same_point(*first.authored_scale, *second.authored_scale)) {
        return false;
    }
    for (unsigned row = 0; row < 4; ++row) {
        for (unsigned column = 0; column < 4; ++column) {
            if (first.local_basis(row, column) != second.local_basis(row, column)) {
                return false;
            }
        }
    }
    return true;
}

void validate_directional_light(LightProperties const& light) {
    auto const& [red, green, blue] = light.color;
    float const intensity = light.intensity;
    if (!std::isfinite(intensity) || intensity < 0.0F) {
        throw std::runtime_error("Directional light illuminance must be finite and nonnegative.");
    }
    for (auto const channel : {red, green, blue}) {
        if (!std::isfinite(channel) || channel < 0.0F) {
            throw std::runtime_error("Directional light RGB must be finite and nonnegative.");
        }
    }
    float const luminance = rec709_luminance(light.color);
    if (intensity > 0.0F && luminance == 0.0F) {
        throw std::runtime_error("A directional light needs a nonzero color at positive illuminance.");
    }
    if (luminance > 0.0F && static_cast<double>(std::max({red, green, blue})) / luminance * intensity > std::numeric_limits<float>::max()) {
        throw std::runtime_error("Directional light radiance exceeds the supported float range.");
    }
}
} // namespace

EntityWorld::EntityWorld(EntityWorld&& other) noexcept(false)
    : next_entity_id(other.next_entity_id), scene_projection(other.scene_projection), registry_(std::move(other.registry_)),
      order_(std::move(other.order_)), locations_(std::move(other.locations_)), transforms_(std::move(other.transforms_)) {
    bindings.swap(other.bindings);
    other.order_.clear();
    other.locations_.clear();
    other.next_entity_id = 1;
    other.scene_projection = false;
    other.transforms_ = TransformSystem{};
}

EntityWorld& EntityWorld::operator=(EntityWorld const& other) {
    if (this != &other) {
        auto replacement = other;
        swap(replacement);
    }
    return *this;
}

EntityWorld& EntityWorld::operator=(EntityWorld&& other) noexcept(false) {
    if (this != &other) {
        // Check both worlds' query/patch guards before transferring either one's
        // contents. A rejected destination must not consume the source world.
        EntityWorld discarded;
        swap(other);
        other.swap(discarded);
    }
    return *this;
}

void EntityWorld::swap(EntityWorld& other) noexcept(false) {
    registry_.swap(other.registry_);
    order_.swap(other.order_);
    locations_.swap(other.locations_);
    std::swap(transforms_, other.transforms_);
    std::swap(next_entity_id, other.next_entity_id);
    bindings.swap(other.bindings);
    std::swap(scene_projection, other.scene_projection);
}

void EntityWorld::reserve(std::size_t const count) {
    registry_.reserve(count);
    order_.reserve(count);
    locations_.reserve(count);
}

std::optional<std::size_t> EntityWorld::index(EntityId const id) const {
    auto const found = locations_.find(id);
    return found == locations_.end() ? std::nullopt : std::optional(found->second.order);
}

ecs::Entity EntityWorld::handle(EntityId const id) const {
    auto const found = locations_.find(id);
    return found == locations_.end() ? ecs::Entity{} : registry_.entity_at_slot(found->second.slot);
}

EntityId EntityWorld::persistent_id(ecs::Entity const entity) const {
    auto const* identity = registry_.try_get<PersistentIdentity>(entity);
    return identity != nullptr ? identity->id : 0;
}

EntityRecord EntityWorld::record(EntityId const id) const {
    auto const   entity = handle(id);
    auto const&  transform = registry_.get<TransformComponent>(entity);
    EntityRecord value{.name = registry_.get<NameComponent>(entity).value,
                       .position = transform.position,
                       .id = id,
                       .parent = registry_.get<ParentComponent>(entity).entity,
                       .local_basis = transform.local_basis,
                       .authored_rotation_degrees = transform.authored_rotation_degrees,
                       .authored_scale = transform.authored_scale};
    auto const   read = [&]<class T>(std::optional<T>& destination) {
        if (auto const* component = registry_.try_get<T>(entity)) {
            destination = *component;
        }
    };
    for_each_authored_component([&](auto d) { read(value.components.*d.member); });
    read(value.composition);
    return value;
}

std::vector<EntityRecord> EntityWorld::records() const {
    std::vector<EntityRecord> result;
    result.reserve(size());
    for (auto const id : order_) {
        result.push_back(record(id));
    }
    return result;
}

void EntityWorld::prepare_record(ecs::Entity const entity, EntityRecord const& value) {
    // Prepare every potentially allocating pool operation before publishing any field.
    // The commit uses noexcept moves of the domain component value types.
    registry_.ensure_revision_capacity(authored_component_count + 5U);
    registry_.prepare<PersistentIdentity>(entity);
    registry_.prepare<NameComponent>(entity);
    registry_.prepare<TransformComponent>(entity);
    registry_.prepare<ParentComponent>(entity);
    auto const prepare = [&]<class T>(std::optional<T> const& component) {
        if (component) {
            registry_.prepare<T>(entity);
        }
    };
    for_each_authored_component([&](auto d) { prepare(value.components.*d.member); });
    prepare(value.composition);
}

void EntityWorld::commit_record(ecs::Entity const entity, EntityRecord value) {
    if (auto const* identity = registry_.try_get<PersistentIdentity>(entity); identity == nullptr) {
        registry_.set<PersistentIdentity>(entity, {value.id});
    }
    if (auto const* name = registry_.try_get<NameComponent>(entity); name == nullptr || name->value != value.name) {
        registry_.set<NameComponent>(entity, {std::move(value.name)});
    }
    TransformComponent const transform{value.position, value.local_basis, value.authored_rotation_degrees, value.authored_scale};
    if (auto const* previous = registry_.try_get<TransformComponent>(entity);
        previous == nullptr || !same_transform(*previous, transform)) {
        registry_.set<TransformComponent>(entity, transform);
    }
    if (auto const* parent = registry_.try_get<ParentComponent>(entity); parent == nullptr || parent->entity != value.parent) {
        registry_.set<ParentComponent>(entity, {value.parent});
    }
    auto const commit = [&]<class T>(std::optional<T>& component) {
        if (component) {
            auto const* current = registry_.try_get<T>(entity);
            if (!current || !(*current == *component)) {
                registry_.set<T>(entity, std::move(*component));
            }
        } else {
            registry_.remove<T>(entity);
        }
    };
    for_each_authored_component([&](auto d) { commit(value.components.*d.member); });
    commit(value.composition);
}

EntityId EntityWorld::insert(EntityRecord value) {
    auto const id = value.id != 0 ? value.id : next_entity_id;
    if (id == 0 || (value.id == 0 && id >= first_inherited_entity_id)) {
        throw std::runtime_error("The scene has exhausted its entity IDs.");
    }
    if (contains(id)) {
        throw std::invalid_argument(std::format("Duplicate entity ID {}.", id));
    }
    value.id = id;
    auto const next = id < first_inherited_entity_id ? std::max(next_entity_id, id + 1) : next_entity_id;
    if (order_.size() == order_.max_size()) {
        throw std::length_error("The scene has exhausted its entity storage.");
    }
    registry_.ensure_revision_capacity(authored_component_count + 7U);
    // The registry checks structural guards before order_ can grow and invalidate
    // a document-order span. Its new entity already reserves rollback capacity.
    auto const entity = registry_.create();
    bool       indexed = false;
    try {
        if (order_.size() == order_.capacity()) {
            auto const growth = std::min(order_.max_size() - order_.size(), std::max<std::size_t>(8, order_.size()));
            order_.reserve(order_.size() + growth);
        }
        prepare_record(entity, value);
        locations_.emplace(id, Location{entity.slot, order_.size()});
        indexed = true;
        commit_record(entity, std::move(value));
        order_.push_back(id);
        next_entity_id = next;
        return id;
    } catch (...) {
        if (indexed) {
            locations_.erase(id);
        }
        registry_.destroy(entity);
        throw;
    }
}

void EntityWorld::replace(EntityRecord value) {
    require_entity(*this, value.id);
    auto const entity = handle(value.id);
    prepare_record(entity, value);
    commit_record(entity, std::move(value));
}

bool EntityWorld::erase(EntityId const id) {
    auto const found = locations_.find(id);
    if (found == locations_.end()) {
        return false;
    }
    auto const row = found->second.order;
    registry_.destroy(registry_.entity_at_slot(found->second.slot));
    std::erase_if(bindings, [id](auto const& binding) { return binding.owner.entity == id; });
    locations_.erase(found);
    order_.erase(order_.begin() + static_cast<std::ptrdiff_t>(row));
    for (auto index = row; index < order_.size(); ++index) {
        locations_.at(order_[index]).order = index;
    }
    return true;
}

void EntityWorld::replace_all(std::vector<EntityRecord> values) {
    EntityWorld replacement;
    replacement.next_entity_id = next_entity_id;
    replacement.bindings = bindings;
    replacement.scene_projection = scene_projection;
    replacement.reserve(values.size());
    for (auto& value : values) {
        replacement.insert(std::move(value));
    }
    *this = std::move(replacement);
}

void EntityWorld::reorder(std::span<EntityId const> const entities) {
    if (entities.size() != size()) {
        throw std::invalid_argument("An entity order must contain every entity exactly once.");
    }
    std::unordered_set<EntityId> unique;
    unique.reserve(size());
    for (auto const id : entities) {
        if (!contains(id) || !unique.insert(id).second) {
            throw std::invalid_argument("An entity order must contain every entity exactly once.");
        }
    }
    if (std::ranges::equal(entities, order_)) {
        return;
    }
    std::vector<EntityId> replacement(entities.begin(), entities.end());
    registry_.touch_structure();
    order_ = std::move(replacement);
    for (std::size_t row = 0; row < order_.size(); ++row) {
        locations_.at(order_[row]).order = row;
    }
}

DirectX::XMVECTOR Camera::forward() const {
    float const horizontal = std::cos(pitch);
    return XMVectorSet(std::sin(yaw) * horizontal, std::sin(pitch), std::cos(yaw) * horizontal, 0.0F);
}

DirectX::XMMATRIX Camera::view() const {
    auto const direction = forward();
    auto const right = XMVectorSet(std::cos(yaw), 0.0F, -std::sin(yaw), 0.0F);
    auto const up = XMVector3Cross(direction, right) * std::cos(roll) - right * std::sin(roll);
    return XMMatrixLookToLH(XMLoadFloat3(&position), direction, up);
}

DirectX::XMMATRIX Camera::projection(float const aspect) const {
    float const image_y = reflected_y ? -1.F : 1.F;
    if (projection_kind == CameraProjection::Orthographic) {
        auto projection = XMMatrixOrthographicLH(orthographic_width_m, orthographic_height_m, near_distance_m, far_distance_m);
        projection.r[1] *= image_y;
        return projection;
    }
    float sine{};
    float cosine{};
    XMScalarSinCos(&sine, &cosine, XMConvertToRadians(vertical_fov_degrees * .5F));
    float const height = cosine / sine;
    float const depth = far_distance_m == 0.0F ? 1.0F : far_distance_m / (far_distance_m - near_distance_m);
    return XMMatrixSet(height / (aspect_ratio > 0.0F ? aspect_ratio : aspect), 0.0F, 0.0F, 0.0F, 0.0F, height * image_y, 0.0F, 0.0F, 0.0F,
                       0.0F, depth, 1.0F, 0.0F, 0.0F, -near_distance_m * depth, 0.0F);
}

void Camera::move(float const forward_distance, float const right_distance, float const up_distance) {
    auto const right = XMVectorSet(std::cos(yaw), 0.0F, -std::sin(yaw), 0.0F);
    auto const offset = forward() * forward_distance + right * right_distance + XMVectorSet(0.0F, up_distance, 0.0F, 0.0F);
    XMStoreFloat3(&position, XMLoadFloat3(&position) + offset);
}

void Camera::turn(float const yaw_delta, float const pitch_delta) {
    yaw = std::remainder(yaw + yaw_delta, XM_2PI);
    pitch = std::clamp(pitch + pitch_delta, -1.55F, 1.55F);
}

bool set_layer_active(EntityWorld& document, EntityId layer, bool active) {
    auto const* current = document.try_get<DataLayerComponent>(layer);
    if (!current) {
        throw std::invalid_argument("Select a data layer.");
    }
    if (current->active == active) {
        return false;
    }
    document.set<DataLayerComponent>(layer, {active});
    return true;
}

bool assign_data_layer(EntityWorld& document, EntityId entity, EntityId layer) {
    if (!document.contains(entity) || document.has<DataLayerComponent>(entity)) {
        throw std::invalid_argument("Select a member entity. A data layer cannot belong to another layer.");
    }
    if (!layer) {
        return document.remove<LayerMembershipComponent>(entity);
    }
    if (!document.contains(layer) || !document.has<DataLayerComponent>(layer)) {
        throw std::invalid_argument("Layer membership requires a data layer in this Scene.");
    }
    if (auto const* current = document.try_get<LayerMembershipComponent>(entity); current && current->layer == layer) {
        return false;
    }
    document.set<LayerMembershipComponent>(entity, {layer});
    return true;
}

void require_unreferenced_layer(EntityWorld const& document, EntityId layer) {
    if (document.has<DataLayerComponent>(layer)) {
        document.each<LayerMembershipComponent>([&](EntityId member, LayerMembershipComponent const& value) {
            if (value.layer == layer) {
                throw std::invalid_argument(std::format("Unassign entity {} before removing its data layer.", member));
            }
        });
    }
}

namespace {
bool active_in_hierarchy(EntityWorld const& document, EntityId entity, bool visual) {
    bool const layers = document.registry().count<DataLayerComponent>() != 0;
    if (!visual && !layers) {
        return true;
    }
    std::size_t remaining = document.size();
    while (entity != 0U) {
        if (remaining-- == 0U) {
            throw std::invalid_argument("Visibility cannot traverse a cyclic hierarchy.");
        }
        if (layers) {
            if (auto const* owner = document.try_get<DataLayerComponent>(entity); owner && !owner->active) {
                return false;
            }
            if (auto const* member = document.try_get<LayerMembershipComponent>(entity);
                member && !document.get<DataLayerComponent>(member->layer).active) {
                return false;
            }
        }
        if (visual) {
            if (auto const* local = document.try_get<VisibilityComponent>(entity); local && !local->visible) {
                return false;
            }
        }
        entity = document.get<ParentComponent>(entity).entity;
    }
    return true;
}
} // namespace

bool entity_visible(EntityWorld const& document, EntityId entity) { return active_in_hierarchy(document, entity, true); }
bool entity_layer_active(EntityWorld const& document, EntityId entity) { return active_in_hierarchy(document, entity, false); }

EntityId allocate_entity_id(EntityWorld& document) {
    if (document.next_entity_id == 0U || document.next_entity_id >= first_inherited_entity_id) {
        throw std::runtime_error("The scene has exhausted its entity IDs.");
    }
    return document.next_entity_id++;
}

void validate_camera_clip(Camera const& camera) {
    validate_camera_clip(CameraComponent{camera.near_distance_m, camera.far_distance_m, camera.vertical_fov_degrees, camera.projection_kind,
                                         camera.aspect_ratio, camera.orthographic_width_m, camera.orthographic_height_m,
                                         camera.medium_absorption, camera.medium_scattering, camera.medium_anisotropy, false,
                                         camera.aperture_f_number});
}

void validate_camera_clip(CameraComponent const& camera) {
    if (!std::isfinite(camera.aperture_f_number) || camera.aperture_f_number <= 0.F) {
        throw std::runtime_error("Camera aperture must be a positive f-number.");
    }
    bool const orthographic = camera.projection_kind == CameraProjection::Orthographic;
    if ((!orthographic && camera.projection_kind != CameraProjection::Perspective) || !std::isfinite(camera.near_distance_m) ||
        !std::isfinite(camera.far_distance_m) || camera.near_distance_m < (orthographic ? 0.0F : std::numeric_limits<float>::min()) ||
        (camera.far_distance_m != 0.0F && camera.far_distance_m <= camera.near_distance_m) ||
        (orthographic && camera.far_distance_m == 0.0F)) {
        throw std::runtime_error("Camera clipping needs an ordered range; perspective far zero means infinity.");
    }
    if (!std::isfinite(camera.vertical_fov_degrees) || camera.vertical_fov_degrees <= 0.0F || camera.vertical_fov_degrees >= 180.0F) {
        throw std::runtime_error("Camera field of view must be between 0 and 180 degrees.");
    }
    if (!std::isfinite(camera.aspect_ratio) || camera.aspect_ratio < 0.0F || !std::isfinite(camera.orthographic_width_m) ||
        camera.orthographic_width_m <= 0.0F || !std::isfinite(camera.orthographic_height_m) || camera.orthographic_height_m <= 0.0F) {
        throw std::runtime_error("Camera aspect and orthographic dimensions must be finite and valid.");
    }
    auto const depth = camera.far_distance_m == 0.0F ? 1.0F : camera.far_distance_m / (camera.far_distance_m - camera.near_distance_m);
    if (!std::isfinite(depth * camera.near_distance_m)) {
        throw std::runtime_error("The camera clipping range is too large to project.");
    }
    auto const valid_coefficients = [](DirectX::XMFLOAT3 value) {
        return std::isfinite(value.x) && value.x >= 0.F && std::isfinite(value.y) && value.y >= 0.F && std::isfinite(value.z) &&
               value.z >= 0.F;
    };
    if (!valid_coefficients(camera.medium_absorption) || !valid_coefficients(camera.medium_scattering) ||
        !std::isfinite(camera.medium_anisotropy) || camera.medium_anisotropy <= -1.F || camera.medium_anisotropy >= 1.F ||
        !valid_coefficients({camera.medium_absorption.x + camera.medium_scattering.x,
                             camera.medium_absorption.y + camera.medium_scattering.y,
                             camera.medium_absorption.z + camera.medium_scattering.z})) {
        throw std::runtime_error("Camera medium needs finite nonnegative extinction and anisotropy strictly between -1 and 1.");
    }
}

void validate_cloth_panel(ClothPanelComponent const& panel) {
    if (!(panel.width_m >= .1F && panel.width_m <= 20.F && panel.height_m >= .1F && panel.height_m <= 20.F)) {
        throw std::invalid_argument("Cloth width and height must each be between 0.1 and 20 m.");
    }
    if (!(panel.wind_mps2 >= -20.F && panel.wind_mps2 <= 20.F)) {
        throw std::invalid_argument("Cloth wind acceleration must be between -20 and 20 m/s².");
    }
}

void validate_particle_emitter(ParticleEmitterComponent const& emitter) {
    auto const in_range = [](float value, float minimum, float maximum) { return value >= minimum && value <= maximum; };
    if (emitter.rate > 4096 || !in_range(emitter.lifetime_s, 0.001F, 120.F)) {
        throw std::invalid_argument("Enter 0–4096 particles per second and a lifetime from 0.001 to 120 seconds.");
    }
    if (!in_range(emitter.radius_m, 0.0001F, 100.F) || !in_range(emitter.width_m, 0.F, 10000.F)) {
        throw std::invalid_argument("Particle radius must be 0.1 mm to 100 m and emitter width 0 to 10 km.");
    }
    if (!in_range(emitter.wind_x_mps, -1000.F, 1000.F) || !in_range(emitter.wind_z_mps, -1000.F, 1000.F) ||
        !in_range(emitter.scatter_mps, 0.F, 1000.F) || !in_range(emitter.rise_mps, -1000.F, 1000.F) ||
        !in_range(emitter.gravity_mps2, -1000.F, 1000.F)) {
        throw std::invalid_argument("Keep particle speeds and acceleration within ±1000 and scatter nonnegative.");
    }
    if (!in_range(emitter.red, 0.F, 1.F) || !in_range(emitter.green, 0.F, 1.F) || !in_range(emitter.blue, 0.F, 1.F) ||
        !in_range(emitter.luminance, 0.F, 1000000.F)) {
        throw std::invalid_argument("Particle color channels must be 0–1 and emission 0–1000000 cd/m².");
    }
}

void validate_light(LightKind const kind, LightProperties const& light) {
    if (kind == LightKind::Directional) {
        validate_directional_light(light);
        return;
    }
    if (!is_local_light(kind)) {
        throw std::invalid_argument("Unknown light component type.");
    }
    for (auto const& [red, green, blue] = light.color; auto const channel : {red, green, blue}) {
        if (!std::isfinite(channel) || channel < 0.0F || channel > 1.0F) {
            throw std::runtime_error("Local light RGB must be between 0 and 1.");
        }
    }
    if (!std::isfinite(light.intensity) || light.intensity < 0.0F || !std::isfinite(light.range) || light.range < 0.0F) {
        throw std::runtime_error("Light intensity must be nonnegative and range must be positive.");
    }
    if (kind == LightKind::Area &&
        (!std::isfinite(light.width_m) || !std::isfinite(light.height_m) || light.width_m <= 0 || light.height_m <= 0)) {
        throw std::invalid_argument("Area light dimensions must be finite and positive.");
    }
    // The minimum can round down by one ULP on a radians-to-degrees conversion.
    if (kind == LightKind::Area && !(light.outer_degrees >= std::nextafter(.5F, 0.F) && light.outer_degrees <= 90.F)) {
        throw std::invalid_argument("Area light half-spread must be between 0.5 and 90 degrees.");
    }
    if (kind == LightKind::Spot &&
        !(light.inner_degrees >= 0.0F && light.inner_degrees < light.outer_degrees && light.outer_degrees <= 90.0F)) {
        throw std::runtime_error("Spotlight angles must satisfy 0 <= inner < outer <= 90 degrees.");
    }
}

std::int64_t sky_clock_days(std::uint32_t const date) {
    using namespace std::chrono;
    auto const year_number = date / 10000U;
    if (year_number < 1900U || year_number > 2100U) {
        throw std::invalid_argument("Sky clock dates must use years from 1900 through 2100.");
    }
    year_month_day const civil{year{static_cast<int>(year_number)}, month{date / 100U % 100U}, day{date % 100U}};
    if (!civil.ok()) {
        throw std::invalid_argument("The sky clock needs a valid Gregorian date.");
    }
    return sys_days{civil}.time_since_epoch().count();
}

SkyClock advance_sky_clock(SkyClock clock, double const minutes) {
    using namespace std::chrono;
    if (!std::isfinite(minutes) || !(clock.hours >= 0.0F && clock.hours < 24.0F)) {
        throw std::invalid_argument("Sky clock elapsed minutes and hours must be finite and in range.");
    }
    auto const           current_day = sky_clock_days(clock.date);
    double const         requested_hours = clock.hours + minutes / 60.0;
    double const         first_hour = static_cast<double>(sky_clock_days(19000101U) - current_day) * 24.0;
    double const         last_hour = static_cast<double>(sky_clock_days(21001231U) - current_day) * 24.0 + std::nextafter(24.0F, 0.0F);
    double const         hours = std::clamp(requested_hours, first_hour, last_hour);
    auto const           days_elapsed = static_cast<std::int64_t>(std::floor(hours / 24.0));
    year_month_day const day{sys_days{days{current_day + days_elapsed}}};
    clock.date = static_cast<unsigned>(static_cast<int>(day.year())) * 10000U + static_cast<unsigned>(day.month()) * 100U +
                 static_cast<unsigned>(day.day());
    clock.hours = std::min(static_cast<float>(hours - static_cast<double>(days_elapsed) * 24.0), std::nextafter(24.0F, 0.0F));
    clock.playing = clock.playing && requested_hours < last_hour;
    return clock;
}

namespace {
constexpr std::array<std::string_view, 4> environment_source_keys{"none", "procedural_atmosphere", "texture", "solid_color"};
}

std::string_view environment_source_key(EnvironmentSource source) { return environment_source_keys.at(static_cast<std::size_t>(source)); }

EnvironmentSource parse_environment_source(std::string_view key) {
    auto const found = std::ranges::find(environment_source_keys, key);
    if (found == environment_source_keys.end()) {
        throw std::invalid_argument("Unknown environment sky source.");
    }
    return static_cast<EnvironmentSource>(found - environment_source_keys.begin());
}

void validate_procedural_sky(ProceduralSkyParameters const& parameters) {
    auto const in_range = [](float value, float minimum, float maximum) {
        return std::isfinite(value) && value >= minimum && value <= maximum;
    };
    if (!in_range(parameters.rayleigh_density, 0.0F, 20.0F) || !in_range(parameters.mie_density, 0.0F, 20.0F) ||
        !in_range(parameters.ozone_density, 0.0F, 20.0F) || !in_range(parameters.mie_anisotropy, 0.0F, 0.95F) ||
        !in_range(parameters.observer_altitude_m, 0.01F, 70'000.0F) || !in_range(parameters.cloud_coverage, 0.0F, 1.0F) ||
        !in_range(parameters.cloud_height_m, 100.0F, 15'000.0F) || !in_range(parameters.cloud_drift_mps, -100.0F, 100.0F) ||
        !in_range(parameters.star_strength, 0.0F, 16.0F) || !in_range(parameters.night_exposure_ev, -8.0F, 12.0F) ||
        !std::ranges::all_of(parameters.ground_albedo, [&](float value) { return in_range(value, 0.0F, 1.0F); }) ||
        parameters.width < 16U || parameters.width > 1024U || parameters.height < 8U || parameters.height > 512U) {
        throw std::invalid_argument("Procedural sky parameters are outside their finite supported ranges.");
    }
}

void validate_environment(Environment const& environment) {
    static_cast<void>(environment_source_key(environment.source));
    validate_procedural_sky(environment.procedural_sky);
    if (std::ranges::any_of(environment.solid_color, [](float channel) { return !(channel >= 0.F && channel <= 1.F); })) {
        throw std::runtime_error("Environment color channels must be between 0 and 1.");
    }
    if (!std::isfinite(environment.strength) || environment.strength < 0.0F) {
        throw std::runtime_error("Environment strength must be finite and nonnegative.");
    }
    if (!std::isfinite(environment.yaw_degrees) || !std::isfinite(environment.pitch_degrees) || !std::isfinite(environment.roll_degrees)) {
        throw std::runtime_error("Environment rotation must be finite.");
    }
    if (environment.sky_clock) {
        auto const& clock = *environment.sky_clock;
        static_cast<void>(sky_clock_days(clock.date));
        if (!(clock.hours >= 0.0F && clock.hours < 24.0F && std::abs(clock.latitude_degrees) <= 90.0F &&
              std::abs(clock.longitude_degrees) <= 180.0F && std::abs(clock.utc_offset_hours) <= 14.0F && clock.sun_lux >= 0.0F &&
              clock.sun_lux <= 1e6F && clock.moon_lux >= 0.0F && clock.moon_lux <= 1e6F && clock.minutes_per_second > 0.0F &&
              clock.minutes_per_second <= 240.0F)) {
            throw std::invalid_argument(
                "Sky clock needs an hour in [0, 24), valid location and UTC offset, nonnegative lux, and positive playback speed.");
        }
    }
    if (!(environment.aerial_strength >= 0.0F && environment.aerial_strength <= 16.0F)) {
        throw std::runtime_error("Aerial perspective strength must be between 0 and 16.");
    }
    if (!(environment.fog_density_per_m >= 0.0F && environment.fog_density_per_m <= 10.0F) ||
        !std::isfinite(environment.fog_base_height_m) ||
        !(environment.fog_height_falloff_m >= 0.01F && environment.fog_height_falloff_m <= 10000.0F) ||
        !(environment.fog_range_m >= 0.0F && environment.fog_range_m <= 100000.0F)) {
        throw std::runtime_error(
            "Fog requires density from 0 to 10 per meter, a finite base height, height falloff from 0.01 to 10000 m, and range from 0 to 100000 m.");
    }
}

EntityId place_mesh(EntityWorld& document, assets::AssetId const mesh, std::string name, XMFLOAT3 position, EntityId const parent) {
    if (!mesh || !valid_point(position)) {
        throw std::invalid_argument("A mesh placement needs an asset ID and a finite position.");
    }
    if (parent != 0U) {
        static_cast<void>(require_entity(document, parent));
    }
    EntityRecord entity;
    entity.name = std::move(name);
    entity.position = position;
    entity.parent = parent;
    entity.components.static_mesh = StaticMeshComponent{.mesh = mesh, .materials = {}};
    entity.id = allocate_entity_id(document);
    return document.insert(std::move(entity));
}

void set_material_slot(EntityWorld& document, EntityId const entity, std::string_view const slot, assets::AssetId const material) {
    if (!geometry_component(document, entity) || slot.empty()) {
        throw std::invalid_argument("A material assignment needs a geometry component and a named slot.");
    }
    auto const assign = [&](StaticMeshComponent& mesh) {
        auto&      overrides = mesh.materials;
        auto const found = std::ranges::find(overrides, slot, &MaterialSlotOverride::slot);
        if (!material) {
            if (found != overrides.end()) {
                overrides.erase(found);
            }
        } else if (found == overrides.end()) {
            overrides.push_back({.slot = std::string(slot), .material = material});
        } else {
            found->material = material;
        }
    };
    if (document.has<TerrainComponent>(entity)) {
        document.patch<TerrainComponent>(entity, [&](auto& terrain) { assign(terrain.surface); });
    } else {
        document.patch<StaticMeshComponent>(entity, assign);
    }
}

StaticMeshComponent const* geometry_component(EntityWorld const& graph, EntityId entity) {
    if (!graph.contains(entity)) {
        return nullptr;
    }
    if (auto const* terrain = graph.try_get<TerrainComponent>(entity)) {
        return &terrain->surface;
    }
    return graph.try_get<StaticMeshComponent>(entity);
}

namespace {
void validate_materials(StaticMeshComponent const& mesh) {
    std::unordered_set<std::string_view> slots;
    for (auto const& binding : mesh.materials) {
        if (binding.slot.empty() || !binding.material || !slots.insert(binding.slot).second) {
            throw std::invalid_argument("Material overrides must name unique slots and valid asset IDs.");
        }
    }
}

void validate_value(StaticMeshComponent const& mesh) {
    if (!mesh.mesh) {
        throw std::invalid_argument("A Static Mesh component requires a mesh asset ID.");
    }
    validate_materials(mesh);
}

void validate_value(TerrainComponent const& terrain) {
    if (bool(terrain.local) == bool(terrain.surface.mesh) || terrain.surface.anchor_height_m) {
        throw std::invalid_argument("A Terrain component requires one local heightfield or shared terrain asset.");
    }
    validate_materials(terrain.surface);
}

void validate_value(AnimationPlayerComponent const& player) {
    if (!player.source || !std::isfinite(player.time_seconds) || player.time_seconds < 0 || !std::isfinite(player.speed)) {
        throw std::invalid_argument("An animation player needs a source, finite speed and nonnegative start time.");
    }
}
void validate_value(AnimationNodeComponent const& node) {
    if (node.morph_weights && !std::ranges::all_of(*node.morph_weights, [](float value) { return std::isfinite(value); })) {
        throw std::invalid_argument("Authored morph weights must be finite.");
    }
}
void validate_value(LightComponent const& light) { validate_light(light.kind, light.properties); }
void validate_value(CameraComponent const& camera) { validate_camera_clip(camera); }
void validate_value(Environment const& environment) { validate_environment(environment); }
void validate_value(ColliderComponent const& collider) {
    if (auto const size = collider.dimensions_m; !valid_point(size) || size.x <= 0.0F || size.y <= 0.0F || size.z <= 0.0F ||
                                                 collider.kind > ColliderComponent::Kind::Mesh ||
                                                 (collider.kind == ColliderComponent::Kind::Mesh && !collider.mesh)) {
        throw std::invalid_argument("A collider needs a valid shape and positive dimensions.");
    }
}
void validate_value(ScriptComponent const& script) {
    if (script.source.empty()) {
        throw std::invalid_argument("A script component needs a source path.");
    }
}
void validate_value(VisibilityComponent const&) {}
void validate_value(DataLayerComponent const&) {}
void validate_value(ParticleEmitterComponent const& emitter) { validate_particle_emitter(emitter); }
void validate_value(ClothPanelComponent const& panel) { validate_cloth_panel(panel); }
void validate_value(LayerMembershipComponent const&) {}
#ifdef TAJS_SCENE_TEST_COMPONENT
void validate_value(TestLinkComponent const& link) {
    if (link.weight < 0) {
        throw std::invalid_argument("A Test Link requires a nonnegative weight.");
    }
}
#endif

template <class T> void validate_registered(EntityWorld const& graph, EntityId id, T const& value) {
    validate_value(value);
    if constexpr (std::is_same_v<T, DataLayerComponent>) {
        if (graph.has<LayerMembershipComponent>(id)) {
            throw std::invalid_argument("A data layer cannot belong to another layer.");
        }
    } else if constexpr (std::is_same_v<T, LayerMembershipComponent>) {
        if (!value.layer || !graph.contains(value.layer) || !graph.has<DataLayerComponent>(value.layer) ||
            graph.has<DataLayerComponent>(id)) {
            throw std::invalid_argument(std::format("Invalid data layer {} for entity {}.", value.layer, id));
        }
    }
    for (auto const& [name, member] : AuthoredComponent<T>::entity_fields()) {
        if (auto target = value.*member; target && !graph.contains(target)) {
            throw std::invalid_argument(std::format("Unknown entity {} in {}.{}.", target, AuthoredComponent<T>::field, name));
        }
    }
}

void validate_geometry_pair(bool mesh, bool terrain) {
    if (mesh && terrain) {
        throw std::invalid_argument("A Terrain component and a Static Mesh cannot share an entity.");
    }
}

using Dependencies = std::vector<assets::AssetId>;
void collect_assets(LinkedSceneInstance const& instance, Dependencies& refs) {
    auto const used = scene_override_references(instance);
    refs.insert(refs.end(), used.begin(), used.end());
    refs.push_back(instance.source);
}
void collect_assets(StaticMeshComponent const& mesh, Dependencies& refs) {
    if (mesh.mesh) {
        refs.push_back(mesh.mesh);
    }
    for (auto const& binding : mesh.materials) {
        refs.push_back(binding.material);
    }
}
void collect_assets(TerrainComponent const& terrain, Dependencies& refs) {
    collect_assets(terrain.surface, refs);
    if (terrain.local) {
        auto const used = assets::terrain_data_references(*terrain.local);
        refs.insert(refs.end(), used.begin(), used.end());
    }
}
template <class T> void collect_assets(T const& value, Dependencies& refs) {
    for (auto const& field : AuthoredComponent<T>::asset_fields()) {
        if (auto asset = value.*field.second) {
            refs.push_back(asset);
        }
    }
}
Dependencies unique_dependencies(Dependencies refs) {
    std::ranges::sort(refs);
    refs.erase(std::ranges::unique(refs).begin(), refs.end());
    return refs;
}
} // namespace

void validate_authored_component(EntityWorld const& graph, EntityId id, EntityComponents const& components) {
    if (!graph.contains(id)) {
        throw std::invalid_argument("Unknown component owner.");
    }
    validate_geometry_pair(components.static_mesh.has_value(), components.terrain.has_value());
    for_each_authored_component([&](auto d) {
        if (auto const& value = components.*d.member) {
            validate_registered(graph, id, *value);
        }
    });
}

std::string scene_binding_field(std::string_view component, std::string_view field) {
    return std::format("/components/{}/{}", component, field);
}

namespace {
void validate_bindings(EntityWorld const& document) {
    auto const check_address = [&](SceneEntityAddress const& address) {
        if (!document.contains(address.entity) || address.entity >= first_inherited_entity_id) {
            throw std::invalid_argument("A Scene binding needs an existing local entity or placement.");
        }
        if (!address.path.empty()) {
            auto const* placement = document.try_get<LinkedSceneInstance>(address.entity);
            if (!placement || address.path.front().composition != placement->source ||
                std::ranges::any_of(address.path, [](auto const& key) {
                    return !key.composition || !key.entity || key.entity >= first_inherited_entity_id;
                })) {
                throw std::invalid_argument("Invalid linked Scene binding path.");
            }
        }
    };
    for (auto it = document.bindings.begin(); it != document.bindings.end(); ++it) {
        auto const& binding = *it;
        check_address(binding.owner);
        check_address(binding.target);
        if ((binding.owner.path.empty() && binding.target.path.empty()) ||
            std::any_of(document.bindings.begin(), it,
                        [&](auto const& previous) { return previous.owner == binding.owner && previous.field == binding.field; })) {
            throw std::invalid_argument("A linked Scene field can have only one binding to a linked member or from one.");
        }
        if (binding.field == "/parent") {
            if (!binding.owner.path.empty() || document.get<ParentComponent>(binding.owner.entity).entity != binding.target.entity) {
                throw std::invalid_argument("A local attachment must belong to its parent placement.");
            }
            continue;
        }
        bool known = false;
        for_each_authored_component([&]<class T>(AuthoredComponent<T> d) {
            for (auto const& [name, field] : d.entity_fields()) {
                if (scene_binding_field(d.field, name) != binding.field)
                    continue;
                known = true;
                if constexpr (std::is_same_v<T, LayerMembershipComponent>) {
                    if ((binding.target.path.empty() && !document.has<DataLayerComponent>(binding.target.entity)) ||
                        (binding.owner.path.empty() && document.has<DataLayerComponent>(binding.owner.entity)))
                        throw std::invalid_argument("Layer membership requires a Data Layer and a non-layer owner.");
                }
                if (binding.owner.path.empty()) {
                    auto const* component = document.try_get<T>(binding.owner.entity);
                    if ((component && component->*field) || (!component && !std::is_same_v<T, LayerMembershipComponent>))
                        throw std::invalid_argument("A local typed binding requires a single unassigned entity field.");
                } else {
                    auto const& link = document.get<LinkedSceneInstance>(binding.owner.entity);
                    auto const  entry = std::ranges::find(link.overrides, binding.owner.path, &SceneEntityOverride::path);
                    if (entry == link.overrides.end())
                        continue;
                    auto const component = std::format("/components/{}", d.field);
                    for (auto const& property : entry->properties) {
                        if (property.property == binding.field ||
                            (property.property == component && (!property.value || std::is_same_v<T, LayerMembershipComponent>)))
                            throw std::invalid_argument("A Scene binding and a property override cannot both assign the same field.");
                    }
                }
            }
        });
        if (!known)
            throw std::invalid_argument("Unknown typed Scene binding field.");
    }
}
} // namespace

void validate_components(EntityWorld const& document) {
    validate_bindings(document);
    document.each<LinkedSceneInstance>([](EntityId, LinkedSceneInstance const& instance) { validate_scene_instance(instance); });
    for_each_authored_component([&]<class T>(AuthoredComponent<T>) {
        document.each<T>([&](EntityId id, T const& value) {
            if constexpr (std::is_same_v<T, TerrainComponent>) {
                validate_geometry_pair(document.has<StaticMeshComponent>(id), true);
            }
            validate_registered(document, id, value);
        });
    });
}

void remap_component_entities(EntityComponents& components, std::unordered_map<EntityId, EntityId> const& mapping, bool require_mapped) {
    for_each_authored_component([&](auto d) {
        if constexpr (!d.entity_fields().empty()) {
            if (auto& value = components.*d.member) {
                for (auto const& field : d.entity_fields()) {
                    auto& target = (*value).*field.second;
                    if (auto found = mapping.find(target); found != mapping.end()) {
                        target = found->second;
                    } else if (target && require_mapped) {
                        throw std::invalid_argument("Linked component references an entity outside the source Scene.");
                    }
                }
            }
        }
    });
}

std::vector<assets::AssetId> entity_asset_references(EntityRecord const& entity) {
    Dependencies refs;
    if (entity.composition) {
        collect_assets(*entity.composition, refs);
    }
    for_each_authored_component([&](auto d) {
        if (auto const& value = entity.components.*d.member) {
            collect_assets(*value, refs);
        }
    });
    return unique_dependencies(std::move(refs));
}

std::vector<assets::AssetId> graph_asset_references(EntityWorld const& document) {
    Dependencies refs;
    document.each<LinkedSceneInstance>([&](EntityId, LinkedSceneInstance const& instance) { collect_assets(instance, refs); });
    for_each_authored_component([&]<class T>(AuthoredComponent<T> d) {
        if constexpr (!d.asset_fields().empty() || std::is_same_v<T, StaticMeshComponent> || std::is_same_v<T, TerrainComponent>) {
            document.each<T>([&](EntityId, T const& value) { collect_assets(value, refs); });
        }
    });
    return unique_dependencies(std::move(refs));
}

GraphReferences graph_references(EntityWorld const& graph) {
    GraphReferences result{.dependencies = graph_asset_references(graph), .mesh_slots = {}};
    graph.each<StaticMeshComponent>([&](EntityId entity, StaticMeshComponent const& mesh) {
        for (auto const& material : mesh.materials) {
            result.mesh_slots.push_back({.mesh = mesh.mesh, .slot = material.slot, .entity = entity, .material = material.material});
        }
    });
    graph.each<TerrainComponent>([&](EntityId entity, TerrainComponent const& terrain) {
        if (terrain.surface.mesh) {
            for (auto const& material : terrain.surface.materials) {
                result.mesh_slots.push_back(
                    {.mesh = terrain.surface.mesh, .slot = material.slot, .entity = entity, .material = material.material});
            }
        }
    });
    return result;
}

EntityWorld capture_subgraph(EntityWorld const& document, EntityId const root) {
    require_entity(document, root);
    std::unordered_multimap<EntityId, EntityId> children;
    document.each<ParentComponent>([&](EntityId id, ParentComponent const& parent) { children.emplace(parent.entity, id); });
    std::unordered_set<EntityId> included{root};
    std::vector<EntityId>        pending{root};
    while (!pending.empty()) {
        auto const id = pending.back();
        pending.pop_back();
        auto const [first, last] = children.equal_range(id);
        for (auto child = first; child != last; ++child) {
            if (!included.insert(child->second).second) {
                throw std::invalid_argument("Cannot capture a cyclic hierarchy.");
            }
            pending.push_back(child->second);
        }
    }
    EntityWorld composition;
    composition.next_entity_id = document.next_entity_id;
    composition.reserve(included.size());
    for (auto const id : document.entities()) {
        if (!included.contains(id)) {
            continue;
        }
        auto entity = document.record(id);
        if (id == root) {
            entity.parent = 0;
            entity.position = {};
        }
        composition.insert(std::move(entity));
    }
    for (auto const& binding : document.bindings) {
        if (!included.contains(binding.owner.entity) || (binding.owner.entity == root && binding.field == "/parent"))
            continue;
        if (!included.contains(binding.target.entity))
            throw std::invalid_argument("A captured Scene cannot keep an external binding. Clear it or include its target.");
        composition.bindings.push_back(binding);
    }
    return composition;
}

EntityTransforms validate_graph(EntityWorld const& document, TransformValidation const validation) {
    validate_components(document);
    for (auto const id : document.entities()) {
        bool const derived = document.scene_projection && id >= first_inherited_entity_id;
        if (id == 0 || (id >= first_inherited_entity_id && !derived) || (!derived && id >= document.next_entity_id)) {
            throw std::runtime_error("Entity IDs must be unique, positive, and less than the next entity ID.");
        }
    }
    if (document.next_entity_id == 0 || document.next_entity_id > first_inherited_entity_id) {
        throw std::runtime_error("Expected a positive authored entity allocator outside the Composition ID range.");
    }
    return EntityTransforms(document, validation);
}
} // namespace tajs::scene
