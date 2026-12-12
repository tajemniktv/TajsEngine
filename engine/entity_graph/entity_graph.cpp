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
    : next_entity_id(other.next_entity_id), composition_projection(other.composition_projection), registry_(std::move(other.registry_)),
      order_(std::move(other.order_)), locations_(std::move(other.locations_)), transforms_(std::move(other.transforms_)) {
    other.order_.clear();
    other.locations_.clear();
    other.next_entity_id = 1;
    other.composition_projection = false;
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
    std::swap(composition_projection, other.composition_projection);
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
    read(value.components.static_mesh);
    read(value.components.terrain);
    read(value.components.light);
    read(value.components.camera);
    read(value.components.environment);
    read(value.components.collider);
    read(value.components.script);
    read(value.components.visibility);
    read(value.components.animation_player);
    read(value.components.animation_node);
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
    registry_.ensure_revision_capacity(32);
    registry_.prepare<PersistentIdentity>(entity);
    registry_.prepare<NameComponent>(entity);
    registry_.prepare<TransformComponent>(entity);
    registry_.prepare<ParentComponent>(entity);
    auto const prepare = [&]<class T>(std::optional<T> const& component) {
        if (component) {
            registry_.prepare<T>(entity);
        }
    };
    prepare(value.components.static_mesh);
    prepare(value.components.terrain);
    prepare(value.components.light);
    prepare(value.components.camera);
    prepare(value.components.environment);
    prepare(value.components.collider);
    prepare(value.components.script);
    prepare(value.components.visibility);
    prepare(value.components.animation_player);
    prepare(value.components.animation_node);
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
            registry_.set<T>(entity, std::move(*component));
        } else {
            registry_.remove<T>(entity);
        }
    };
    commit(value.components.static_mesh);
    commit(value.components.terrain);
    commit(value.components.light);
    commit(value.components.camera);
    commit(value.components.environment);
    commit(value.components.collider);
    commit(value.components.script);
    commit(value.components.visibility);
    commit(value.components.animation_player);
    commit(value.components.animation_node);
    commit(value.composition);
}

EntityId EntityWorld::insert(EntityRecord value) {
    auto const id = value.id != 0 ? value.id : next_entity_id;
    if (id == 0 || (value.id == 0 && id >= first_composition_entity_id)) {
        throw std::runtime_error("The scene has exhausted its entity IDs.");
    }
    if (contains(id)) {
        throw std::invalid_argument(std::format("Duplicate entity ID {}.", id));
    }
    value.id = id;
    auto const next = id < first_composition_entity_id ? std::max(next_entity_id, id + 1) : next_entity_id;
    if (order_.size() == order_.max_size()) {
        throw std::length_error("The scene has exhausted its entity storage.");
    }
    registry_.ensure_revision_capacity(64);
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
    replacement.composition_projection = composition_projection;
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

bool entity_visible(EntityWorld const& document, EntityId entity) {
    std::size_t remaining = document.size();
    while (entity != 0U) {
        if (remaining-- == 0U) {
            throw std::invalid_argument("Visibility cannot traverse a cyclic hierarchy.");
        }
        if (auto const* local = document.try_get<VisibilityComponent>(entity); local && !local->visible) {
            return false;
        }
        entity = document.get<ParentComponent>(entity).entity;
    }
    return true;
}

EntityId allocate_entity_id(EntityWorld& document) {
    if (document.next_entity_id == 0U || document.next_entity_id >= first_composition_entity_id) {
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

void validate_components(EntityWorld const& document) {
    document.each<AnimationPlayerComponent>([](EntityId, AnimationPlayerComponent const& player) {
        if (!player.source || !std::isfinite(player.time_seconds) || player.time_seconds < 0 || !std::isfinite(player.speed)) {
            throw std::invalid_argument("An animation player needs a source, finite speed and nonnegative start time.");
        }
    });
    document.each<AnimationNodeComponent>([](EntityId, AnimationNodeComponent const& node) {
        if (node.morph_weights && !std::ranges::all_of(*node.morph_weights, [](float value) { return std::isfinite(value); })) {
            throw std::invalid_argument("Authored morph weights must be finite.");
        }
    });
    document.each<CompositionInstance>([](EntityId, CompositionInstance const& instance) { validate_composition_instance(instance); });
    auto const validate_materials = [](StaticMeshComponent const& mesh) {
        std::unordered_set<std::string_view> slots;
        for (auto const& override : mesh.materials) {
            if (override.slot.empty() || !override.material || !slots.insert(override.slot).second) {
                throw std::invalid_argument("Material overrides must name unique slots and valid asset IDs.");
            }
        }
    };
    document.each<StaticMeshComponent>([&](EntityId, StaticMeshComponent const& mesh) {
        if (!mesh.mesh) {
            throw std::invalid_argument("A Static Mesh component requires a mesh asset ID.");
        }
        validate_materials(mesh);
    });
    document.each<TerrainComponent>([&](EntityId id, TerrainComponent const& terrain) {
        if (document.has<StaticMeshComponent>(id) || bool(terrain.local) == bool(terrain.surface.mesh) || terrain.surface.anchor_height_m) {
            throw std::invalid_argument("A Terrain component requires one local heightfield or shared terrain asset.");
        }
        validate_materials(terrain.surface);
    });
    document.each<LightComponent>([](EntityId, LightComponent const& light) { validate_light(light.kind, light.properties); });
    document.each<CameraComponent>([](EntityId, CameraComponent const& camera) { validate_camera_clip(camera); });
    document.each<Environment>([](EntityId, Environment const& environment) { validate_environment(environment); });
    document.each<ColliderComponent>([](EntityId, ColliderComponent const& collider) {
        if (auto const size = collider.dimensions_m; !valid_point(size) || size.x <= 0.0F || size.y <= 0.0F || size.z <= 0.0F ||
                                                     collider.kind > ColliderComponent::Kind::Mesh ||
                                                     (collider.kind == ColliderComponent::Kind::Mesh && !collider.mesh)) {
            throw std::invalid_argument("A collider needs a valid shape and positive dimensions.");
        }
    });
    document.each<ScriptComponent>([](EntityId, ScriptComponent const& script) {
        if (script.source.empty()) {
            throw std::invalid_argument("A script component needs a source path.");
        }
    });
}

namespace {
void append_terrain_references(TerrainComponent const& terrain, std::vector<assets::AssetId>& references) {
    if (terrain.surface.mesh) {
        references.push_back(terrain.surface.mesh);
    }
    for (auto const& binding : terrain.surface.materials) {
        references.push_back(binding.material);
    }
    if (terrain.local) {
        auto const used = assets::terrain_data_references(*terrain.local);
        references.insert(references.end(), used.begin(), used.end());
    }
}
} // namespace

std::vector<assets::AssetId> entity_asset_references(EntityRecord const& entity) {
    std::vector<assets::AssetId> references;
    if (entity.composition) {
        references = composition_override_references(*entity.composition);
        references.push_back(entity.composition->source);
    }
    auto const& parts = entity.components;
    if (parts.static_mesh) {
        references.push_back(parts.static_mesh->mesh);
        for (auto const& override : parts.static_mesh->materials) {
            references.push_back(override.material);
        }
    }
    if (parts.terrain) {
        append_terrain_references(*parts.terrain, references);
    }
    if (parts.environment && parts.environment->texture) {
        references.push_back(parts.environment->texture);
    }
    if (parts.collider && parts.collider->mesh) {
        references.push_back(parts.collider->mesh);
    }
    if (parts.animation_player) {
        references.push_back(parts.animation_player->source);
    }
    std::ranges::sort(references);
    auto const unique = std::ranges::unique(references);
    static_cast<void>(references.erase(unique.begin(), unique.end()));
    return references;
}

std::vector<assets::AssetId> graph_asset_references(EntityWorld const& document) {
    std::vector<assets::AssetId> references;
    document.each<AnimationPlayerComponent>([&](EntityId, AnimationPlayerComponent const& player) { references.push_back(player.source); });
    document.each<CompositionInstance>([&](EntityId, CompositionInstance const& instance) {
        auto const used = composition_override_references(instance);
        references.insert(references.end(), used.begin(), used.end());
        references.push_back(instance.source);
    });
    document.each<StaticMeshComponent>([&](EntityId, StaticMeshComponent const& mesh) {
        references.push_back(mesh.mesh);
        for (auto const& slot : mesh.materials) {
            references.push_back(slot.material);
        }
    });
    document.each<TerrainComponent>([&](EntityId, TerrainComponent const& terrain) { append_terrain_references(terrain, references); });
    document.each<Environment>([&](EntityId, Environment const& environment) {
        if (environment.texture) {
            references.push_back(environment.texture);
        }
    });
    document.each<ColliderComponent>([&](EntityId, ColliderComponent const& collider) {
        if (collider.mesh) {
            references.push_back(collider.mesh);
        }
    });
    std::ranges::sort(references);
    auto const unique = std::ranges::unique(references);
    references.erase(unique.begin(), unique.end());
    return references;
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
    return composition;
}

EntityTransforms validate_graph(EntityWorld const& document, TransformValidation const validation) {
    validate_components(document);
    for (auto const id : document.entities()) {
        bool const derived = document.composition_projection && id >= first_composition_entity_id;
        if (id == 0 || (id >= first_composition_entity_id && !derived) || (!derived && id >= document.next_entity_id)) {
            throw std::runtime_error("Entity IDs must be unique, positive, and less than the next entity ID.");
        }
    }
    if (document.next_entity_id == 0 || document.next_entity_id > first_composition_entity_id) {
        throw std::runtime_error("Expected a positive authored entity allocator outside the Composition ID range.");
    }
    return EntityTransforms(document, validation);
}
} // namespace tajs::scene
