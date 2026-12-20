#include "engine/scene/authoring.h"
#include "engine/scene/scene_instances.h"

#include "engine/scene/components.h"
#include "engine/scene/document_validation.h"
#include "engine/assets/engine_content.h"
#include "engine/scene/procedural_authoring.h"
#include "engine/scene/world_cells.h"
#include "engine/platform/image.h"
#include <cwchar>
#include "engine/core/units.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace tajs::scene {
namespace {
float& axis(DirectX::XMFLOAT3& vector, unsigned const component) {
    switch (component) {
        case 0U:
            return vector.x;
        case 1U:
            return vector.y;
        case 2U:
            return vector.z;
        default:
            throw std::invalid_argument("This property has three components.");
    }
}

template <class Component> struct NumericComponentProperty {
    std::string_view key;
    float Component::* member;
    bool               distance = false;
};

constexpr std::array camera_properties{
    NumericComponentProperty<CameraComponent>{"camera.fov", &CameraComponent::vertical_fov_degrees},
    NumericComponentProperty<CameraComponent>{"camera.aspect", &CameraComponent::aspect_ratio},
    NumericComponentProperty<CameraComponent>{"camera.width", &CameraComponent::orthographic_width_m, true},
    NumericComponentProperty<CameraComponent>{"camera.height", &CameraComponent::orthographic_height_m, true},
    NumericComponentProperty<CameraComponent>{"camera.medium_anisotropy", &CameraComponent::medium_anisotropy},
    NumericComponentProperty<CameraComponent>{"camera.aperture", &CameraComponent::aperture_f_number},
};

constexpr std::array environment_properties{
    NumericComponentProperty<Environment>{"environment.strength", &Environment::strength},
    NumericComponentProperty<Environment>{"environment.yaw", &Environment::yaw_degrees},
    NumericComponentProperty<Environment>{"environment.pitch", &Environment::pitch_degrees},
    NumericComponentProperty<Environment>{"environment.roll", &Environment::roll_degrees},
    NumericComponentProperty<Environment>{"environment.aerial_strength", &Environment::aerial_strength},
    NumericComponentProperty<Environment>{"environment.fog_density", &Environment::fog_density_per_m},
    NumericComponentProperty<Environment>{"environment.fog_base_height", &Environment::fog_base_height_m, true},
    NumericComponentProperty<Environment>{"environment.fog_height_falloff", &Environment::fog_height_falloff_m, true},
    NumericComponentProperty<Environment>{"environment.fog_range", &Environment::fog_range_m, true},
};

constexpr std::array clock_properties{
    NumericComponentProperty<SkyClock>{"hours", &SkyClock::hours},
    NumericComponentProperty<SkyClock>{"latitude", &SkyClock::latitude_degrees},
    NumericComponentProperty<SkyClock>{"longitude", &SkyClock::longitude_degrees},
    NumericComponentProperty<SkyClock>{"utc_offset", &SkyClock::utc_offset_hours},
    NumericComponentProperty<SkyClock>{"sun_lux", &SkyClock::sun_lux},
    NumericComponentProperty<SkyClock>{"moon_lux", &SkyClock::moon_lux},
    NumericComponentProperty<SkyClock>{"minutes_per_second", &SkyClock::minutes_per_second},
};

std::uint32_t parse_sky_date(std::string_view const input) {
    auto const digits = [](std::string_view part) {
        std::uint32_t value{};
        auto const [end, error] = std::from_chars(part.data(), part.data() + part.size(), value);
        if (error != std::errc{} || end != part.data() + part.size()) {
            throw std::invalid_argument("Enter the sky clock date as YYYY-MM-DD.");
        }
        return value;
    };
    if (input.size() != 10U || input[4U] != '-' || input[7U] != '-') {
        throw std::invalid_argument("Enter the sky clock date as YYYY-MM-DD.");
    }
    return digits(input.substr(0U, 4U)) * 10000U + digits(input.substr(5U, 2U)) * 100U + digits(input.substr(8U, 2U));
}

bool edit_sky_clock(EntityWorld& document, EntityId entity, std::string_view key, std::string_view input) {
    auto const* current = document.try_get<Environment>(entity);
    if (!current) {
        throw std::invalid_argument(std::format("The entity does not expose property 'environment.clock.{}'.", key));
    }
    auto       staged = *current;
    auto const toggle = [&] {
        if (input != "true" && input != "false") {
            throw std::invalid_argument("Enter true or false for the sky clock toggle.");
        }
        return input == "true";
    };
    if (key == "enabled") {
        staged.sky_clock = toggle() ? std::optional{current->sky_clock.value_or(SkyClock{})} : std::nullopt;
    } else if (!staged.sky_clock) {
        throw std::invalid_argument("Enable the sky clock before setting its controls.");
    } else if (key == "playing") {
        staged.sky_clock->playing = toggle();
    } else if (key == "date") {
        staged.sky_clock->date = parse_sky_date(input);
    } else if (key == "step_minutes" && staged.sky_clock->playing) {
        throw std::invalid_argument("Pause the sky clock before stepping.");
    } else if (key == "step_minutes") {
        staged.sky_clock = advance_sky_clock(*staged.sky_clock, parse_finite_number(input));
    } else if (auto const property = std::ranges::find(clock_properties, key, &NumericComponentProperty<SkyClock>::key);
               property != clock_properties.end()) {
        (*staged.sky_clock).*property->member = parse_finite_number(input);
        staged.sky_clock->playing = staged.sky_clock->playing && key != "hours";
    } else {
        throw std::invalid_argument("Unknown sky clock property.");
    }
    if (staged.sky_clock == current->sky_clock) {
        return false;
    }
    validate_environment(staged);
    document.set<Environment>(entity, std::move(staged));
    return true;
}

template <class Component, std::size_t Count>
bool edit_component_number(EntityWorld& document, EntityId entity, std::array<NumericComponentProperty<Component>, Count> const& properties,
                           std::string_view key, std::string_view input, void (*validate)(Component const&)) {
    auto const* component = document.try_get<Component>(entity);
    auto const  field = std::ranges::find(properties, key, &NumericComponentProperty<Component>::key);
    if (!component || field == properties.end()) {
        throw std::invalid_argument(std::format("The entity does not expose property '{}'.", key));
    }
    float const next = field->distance ? parse_distance_meters(input) : parse_finite_number(input);
    if ((*component).*field->member == next) {
        return false;
    }
    auto staged = *component;
    staged.*field->member = next;
    validate(staged);
    document.set<Component>(entity, std::move(staged));
    return true;
}

} // namespace

bool set_entity_name(EntityWorld& document, EntityId const entity, std::string_view const name) {
    if (name.find_first_of("\r\n") != std::string_view::npos || name.find('\0') != std::string_view::npos) {
        throw std::invalid_argument("An entity name must fit on one line.");
    }
    auto const& current = document.get<NameComponent>(entity).value;
    if (current == name) {
        return false;
    }
    document.set<NameComponent>(entity, NameComponent{std::string(name)});
    return true;
}

bool set_local_position_component(EntityWorld& document, EntityId const entity, unsigned const component, std::string_view const distance) {
    auto const position = parse_distance_meters(distance);
    auto       transform = document.get<TransformComponent>(entity);
    if (axis(transform.position, component) == position) {
        return false;
    }
    axis(transform.position, component) = position;
    document.set<TransformComponent>(entity, std::move(transform));
    return true;
}

namespace {
float vertical_fov_from_focal_length(std::string_view value) {
    auto const focal_length = parse_finite_number(value);
    if (focal_length <= 0.F) {
        throw std::invalid_argument("Focal length must be positive.");
    }
    // A fixed 24 mm image height keeps focal length and vertical FOV in sync.
    return DirectX::XMConvertToDegrees(2.F * std::atan(12.F / focal_length));
}

bool edit_camera_optics(EntityWorld& document, PropertyEdit const& edit, std::string_view value) {
    auto const& current = document.get<CameraComponent>(edit.entity);
    auto        staged = current;
    if (edit.property == "camera.clipping") {
        if (value != "project" && value != "custom") {
            throw std::invalid_argument("Choose project or custom clipping.");
        }
        staged.inherit_clipping = value == "project";
    } else if (edit.property == "camera.focal_length") {
        staged.vertical_fov_degrees = vertical_fov_from_focal_length(value);
    } else {
        auto& distance = edit.property == "camera.near" ? staged.near_distance_m : staged.far_distance_m;
        distance = parse_distance_meters(value);
        staged.inherit_clipping = false;
    }
    validate_camera_clip(staged);
    if (staged == current) {
        return false;
    }
    document.set<CameraComponent>(edit.entity, staged);
    return true;
}

constexpr std::string_view sky_prefix = "environment.sky.";

bool set_environment_source(Environment& staged, std::string_view value) {
    auto const source = parse_environment_source(value);
    if (source == staged.sky_source()) {
        return false;
    }
    if (source != EnvironmentSource::Texture) {
        staged.texture = {};
    }
    staged.source = source;
    if (source == EnvironmentSource::ProceduralAtmosphere && !staged.sky_clock) {
        staged.sky_clock.emplace();
    }
    return true;
}

bool edit_environment_source_property(EntityWorld& document, PropertyEdit const& edit, std::string_view value) {
    auto const& current = document.get<Environment>(edit.entity);
    auto        staged = current;
    bool const  editing_source = edit.property == "environment.source";
    if (editing_source && !set_environment_source(staged, value)) {
        return false;
    }
    if (edit.property.starts_with(sky_prefix)) {
        edit_sky_parameter(staged.procedural_sky, edit.property.substr(sky_prefix.size()), edit.value);
    } else if (!editing_source) {
        constexpr std::array channels{"environment.color.r", "environment.color.g", "environment.color.b"};
        auto const           channel = std::ranges::find(channels, edit.property);
        if (channel == channels.end()) {
            throw std::invalid_argument("Unknown environment color channel.");
        }
        staged.solid_color[static_cast<std::size_t>(channel - channels.begin())] = parse_finite_number(value);
    }
    validate_environment(staged);
    if (staged == current) {
        return false;
    }
    document.set<Environment>(edit.entity, std::move(staged));
    return true;
}
} // namespace

bool apply_property_edit(EntityWorld& document, PropertyEdit const& edit) {
    if (edit.property.starts_with("cloth.")) {
        auto const&               current = document.get<ClothPanelComponent>(edit.entity);
        auto                      staged = current;
        ClothPanelComponent const defaults;
        if (edit.property == "cloth.width_m") {
            staged.width_m = edit.value ? parse_distance_meters(*edit.value) : defaults.width_m;
        } else if (edit.property == "cloth.height_m") {
            staged.height_m = edit.value ? parse_distance_meters(*edit.value) : defaults.height_m;
        } else if (edit.property == "cloth.wind_mps2") {
            staged.wind_mps2 = edit.value ? parse_finite_number(*edit.value) : defaults.wind_mps2;
        } else {
            throw std::invalid_argument("Unknown cloth property.");
        }
        validate_cloth_panel(staged);
        if (current == staged) {
            return false;
        }
        document.set(edit.entity, staged);
        return true;
    }
    if (edit.property.starts_with("particles.")) {
        auto const&                    current = document.get<ParticleEmitterComponent>(edit.entity);
        auto                           staged = current;
        ParticleEmitterComponent const defaults;
        if (edit.property == "particles.seed" || edit.property == "particles.rate") {
            auto const member = edit.property == "particles.seed" ? &ParticleEmitterComponent::seed : &ParticleEmitterComponent::rate;
            staged.*member = defaults.*member;
            if (edit.value) {
                auto const& value = *edit.value;
                auto const [end, error] = std::from_chars(value.data(), value.data() + value.size(), staged.*member);
                if (error != std::errc{} || end != value.data() + value.size()) {
                    throw std::invalid_argument("Enter a nonnegative whole number.");
                }
            }
        } else if (edit.property == "particles.prewarm") {
            if (edit.value && *edit.value != "true" && *edit.value != "false") {
                throw std::invalid_argument("Prewarm must be true or false.");
            }
            staged.prewarm = edit.value ? *edit.value == "true" : defaults.prewarm;
        } else {
            auto const field = std::ranges::find(particle_properties, edit.property, &ParticleProperty::key);
            if (field == particle_properties.end()) {
                throw std::invalid_argument("Unknown particle property.");
            }
            staged.*field->field = !edit.value       ? defaults.*field->field
                                   : field->distance ? parse_distance_meters(*edit.value)
                                                     : parse_finite_number(*edit.value);
        }
        validate_particle_emitter(staged);
        if (current == staged) {
            return false;
        }
        document.set(edit.entity, staged);
        return true;
    }
    if (edit.property == "layer.active") {
        if (edit.value && *edit.value != "true" && *edit.value != "false") {
            throw std::invalid_argument("Layer activation must be true or false.");
        }
        return set_layer_active(document, edit.entity, !edit.value || *edit.value == "true");
    }
    if (edit.property == "layer.member") {
        EntityId layer = 0;
        if (edit.value) {
            auto const& value = *edit.value;
            auto const [end, error] = std::from_chars(value.data(), value.data() + value.size(), layer);
            if (error != std::errc{} || end != value.data() + value.size()) {
                throw std::invalid_argument("Enter a data layer entity ID or zero to clear membership.");
            }
        }
        return assign_data_layer(document, edit.entity, layer);
    }
    if (edit.property.starts_with("animation.") || edit.property.starts_with("animation_node.")) {
        auto const boolean = [](std::string_view value) {
            if (value != "true" && value != "false") {
                throw std::invalid_argument("Enter true or false.");
            }
            return value == "true";
        };
        auto const index = [](std::string_view value) {
            std::uint32_t result{};
            auto const [end, error] = std::from_chars(value.data(), value.data() + value.size(), result);
            if (error != std::errc{} || end != value.data() + value.size()) {
                throw std::invalid_argument("Enter a nonnegative whole index.");
            }
            return result;
        };
        if (edit.property.starts_with("animation_node.")) {
            auto next = document.get<AnimationNodeComponent>(edit.entity);
            if (edit.property == "animation_node.weights") {
                next.morph_weights.reset();
                if (edit.value && !edit.value->empty()) {
                    next.morph_weights.emplace();
                    std::string_view remaining = *edit.value;
                    for (;;) {
                        auto const comma = remaining.find(',');
                        next.morph_weights->push_back(parse_finite_number(remaining.substr(0, comma)));
                        if (comma == std::string_view::npos) {
                            break;
                        }
                        remaining.remove_prefix(comma + 1U);
                    }
                }
            } else if (edit.value && edit.property == "animation_node.index") {
                next.index = index(*edit.value);
            } else if (edit.value && edit.property == "animation_node.transform") {
                next.apply_transform = boolean(*edit.value);
            } else {
                throw std::invalid_argument("Unsupported Animation Node property.");
            }
            if (next == document.get<AnimationNodeComponent>(edit.entity)) {
                return false;
            }
            document.set<AnimationNodeComponent>(edit.entity, std::move(next));
        } else {
            if (!edit.value) {
                throw std::invalid_argument("Animation Player properties need a value.");
            }
            auto        next = document.get<AnimationPlayerComponent>(edit.entity);
            auto const& value = *edit.value;
            if (edit.property == "animation.source") {
                next.source = assets::parse_asset_id(value);
                next.clip = 0;
                next.time_seconds = 0;
            } else if (edit.property == "animation.clip") {
                next.clip = index(value);
                next.time_seconds = 0;
            } else if (edit.property == "animation.time") {
                next.time_seconds = parse_finite_number(value);
                if (next.time_seconds < 0) {
                    throw std::invalid_argument("Start time cannot be negative.");
                }
            } else if (edit.property == "animation.speed") {
                next.speed = parse_finite_number(value);
            } else if (edit.property == "animation.playing") {
                next.playing = boolean(value);
            } else if (edit.property == "animation.loop") {
                next.loop = boolean(value);
            } else {
                throw std::invalid_argument("Unsupported Animation Player property.");
            }
            if (next == document.get<AnimationPlayerComponent>(edit.entity)) {
                return false;
            }
            document.set<AnimationPlayerComponent>(edit.entity, std::move(next));
        }
        return true;
    }
    if (auto const mesh_property = std::ranges::find(static_mesh_properties, edit.property, &StaticMeshProperty::key);
        mesh_property != static_mesh_properties.end()) {
        auto const* mesh = geometry_component(document, edit.entity);
        if (mesh == nullptr) {
            throw std::invalid_argument("Select an entity with a Static Mesh Component.");
        }
        if (edit.value && *edit.value != "true" && *edit.value != "false") {
            throw std::invalid_argument("Enter true or false for this property.");
        }
        bool const requested = edit.value ? *edit.value == "true" : mesh_property->default_value;
        auto const current = (*mesh).*mesh_property->field;
        if (current == requested) {
            return false;
        }
        if (document.has<TerrainComponent>(edit.entity)) {
            document.patch<TerrainComponent>(edit.entity, [&](auto& terrain) { terrain.surface.*mesh_property->field = requested; });
        } else {
            document.patch<StaticMeshComponent>(edit.entity, [&](auto& component) { component.*mesh_property->field = requested; });
        }
        return true;
    }
    if (!edit.value) {
        throw std::invalid_argument(std::format("Unsupported property reset for '{}'.", edit.property));
    }
    auto const& value = *edit.value;
    if (edit.property == "visibility.visible") {
        if (value != "true" && value != "false") {
            throw std::invalid_argument("Visibility must be true or false.");
        }
        bool const  next = value == "true";
        auto const* previous = document.try_get<VisibilityComponent>(edit.entity);
        if ((!previous && next) || (previous && previous->visible == next)) {
            return false;
        }
        document.set<VisibilityComponent>(edit.entity, {next});
        return true;
    }
    if (edit.property == "name") {
        return set_entity_name(document, edit.entity, value);
    }
    if (auto const component = std::ranges::find(local_position_properties, edit.property); component != local_position_properties.end()) {
        return set_local_position_component(document, edit.entity, static_cast<unsigned>(component - local_position_properties.begin()),
                                            value);
    }
    if (auto const rotation = std::ranges::find(local_rotation_properties, edit.property); rotation != local_rotation_properties.end()) {
        return set_local_rotation_axis(document, edit.entity, static_cast<unsigned>(rotation - local_rotation_properties.begin()),
                                       parse_finite_number(value));
    }
    if (auto const scale = std::ranges::find(local_scale_properties, edit.property); scale != local_scale_properties.end()) {
        return set_local_scale_axis(document, edit.entity, static_cast<unsigned>(scale - local_scale_properties.begin()),
                                    parse_finite_number(value));
    }
    if (edit.property == "camera.clipping" || edit.property == "camera.near" || edit.property == "camera.far" ||
        edit.property == "camera.focal_length") {
        return edit_camera_optics(document, edit, value);
    }
    if (edit.property == "camera.projection") {
        auto staged = document.get<CameraComponent>(edit.entity);
        if (value != "perspective" && value != "orthographic") {
            throw std::invalid_argument("Camera projection must be perspective or orthographic.");
        }
        auto const projection = value == "orthographic" ? CameraProjection::Orthographic : CameraProjection::Perspective;
        if (staged.projection_kind == projection) {
            return false;
        }
        staged.projection_kind = projection;
        if (projection == CameraProjection::Orthographic && staged.far_distance_m == 0.0F) {
            staged.far_distance_m = std::max(Camera::far_clip, staged.near_distance_m * 2.0F);
        }
        if (projection == CameraProjection::Perspective && staged.near_distance_m == 0.0F) {
            staged.near_distance_m = std::min(Camera::near_clip, staged.far_distance_m * 0.5F);
        }
        validate_camera_clip(staged);
        document.set<CameraComponent>(edit.entity, staged);
        return true;
    }
    if (edit.property.starts_with("camera.")) {
        for (bool const absorption : {true, false}) {
            auto const& properties = absorption ? camera_absorption_properties : camera_scattering_properties;
            auto const  channel = std::ranges::find(properties, edit.property);
            if (channel != properties.end()) {
                auto       staged = document.get<CameraComponent>(edit.entity);
                auto&      target = axis(absorption ? staged.medium_absorption : staged.medium_scattering,
                                         static_cast<unsigned>(channel - properties.begin()));
                auto const next = parse_finite_number(value);
                if (target == next) {
                    return false;
                }
                target = next;
                validate_camera_clip(staged);
                document.set<CameraComponent>(edit.entity, staged);
                return true;
            }
        }
        return edit_component_number(document, edit.entity, camera_properties, edit.property, value, validate_camera_clip);
    }
    constexpr std::string_view clock_prefix = "environment.clock.";
    if (edit.property.starts_with(clock_prefix)) {
        return edit_sky_clock(document, edit.entity, edit.property.substr(clock_prefix.size()), value);
    }
    if (edit.property == "environment.source" || edit.property.starts_with(sky_prefix) || edit.property.starts_with("environment.color.")) {
        return edit_environment_source_property(document, edit, value);
    }
    if (edit.property.starts_with("environment.")) {
        return edit_component_number(document, edit.entity, environment_properties, edit.property, value, validate_environment);
    }
    if (auto const* light = document.try_get<LightComponent>(edit.entity); light && edit.property.starts_with("light.")) {
        auto       staged = *light;
        auto const channel = std::ranges::find(light_color_properties, edit.property);
        if (edit.property == "light.shape" && staged.kind == LightKind::Area) {
            if (value != "rectangle" && value != "ellipse") {
                throw std::invalid_argument("Expected rectangle or ellipse.");
            }
            staged.properties.ellipse = value == "ellipse";
        } else if (edit.property == "light.aperture" && staged.kind == LightKind::Area) {
            if (value != "fast" && value != "dense")
                throw std::invalid_argument("Expected fast or dense aperture integration.");
            staged.properties.dense_aperture = value == "dense";
        } else if (edit.property == "light.casts_shadows") {
            if (value != "true" && value != "false") {
                throw std::invalid_argument("Expected true or false.");
            }
            staged.properties.shadows = value == "true";
        } else {
            float* target = nullptr;
            if (channel != light_color_properties.end()) {
                target = &axis(staged.properties.color, static_cast<unsigned>(channel - light_color_properties.begin()));
            } else if (edit.property == "light.intensity") {
                target = &staged.properties.intensity;
            } else if (edit.property == "light.range" && staged.kind != LightKind::Directional) {
                target = &staged.properties.range;
            } else if (edit.property == "light.width" && staged.kind == LightKind::Area) {
                target = &staged.properties.width_m;
            } else if (edit.property == "light.height" && staged.kind == LightKind::Area) {
                target = &staged.properties.height_m;
            } else if (edit.property == "light.inner_angle" && staged.kind == LightKind::Spot) {
                target = &staged.properties.inner_degrees;
            } else if (edit.property == "light.outer_angle" && (staged.kind == LightKind::Spot || staged.kind == LightKind::Area)) {
                target = &staged.properties.outer_degrees;
            }
            if (target == nullptr) {
                throw std::invalid_argument("This light does not expose that property.");
            }
            float const next = (edit.property == "light.range" || edit.property == "light.width" || edit.property == "light.height")
                                   ? parse_distance_meters(value)
                                   : parse_finite_number(value);
            if (*target == next) {
                return false;
            }
            *target = next;
        }
        validate_light(staged.kind, staged.properties);
        document.set<LightComponent>(edit.entity, std::move(staged));
        return true;
    }
    throw std::invalid_argument(std::format("Unsupported property edit for '{}'.", edit.property));
}

bool apply_property_edits(EntityWorld& document, std::span<PropertyEdit const> edits) {
    if (edits.empty()) {
        return false;
    }
    auto staged = document;
    bool changed = false;
    for (auto const& edit : edits) {
        try {
            if (apply_property_edit(staged, edit)) {
                changed = true;
            }
        } catch (std::exception const& error) {
            throw std::invalid_argument(std::format("Entity {} property '{}': {}", edit.entity, edit.property, error.what()));
        }
    }
    if (changed) {
        document = std::move(staged);
    }
    return changed;
}

EntityId create_entity(EntityWorld& document, assets::AssetDatabase& database, EntityTemplate kind, DirectX::XMFLOAT3 position) {
    if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) {
        throw std::invalid_argument("Entity position must be finite.");
    }
    auto const&  descriptor = entity_template_descriptors.at(static_cast<unsigned>(kind));
    EntityRecord entity;
    entity.name = descriptor.label;
    entity.position = position;
    static_cast<void>(database);
    if (auto const component = descriptor.component) {
        assets::AssetId mesh;
        if (descriptor.primitive) {
            mesh = assets::engine_primitive_id(*descriptor.primitive);
        }
        attach_component(entity.components, *component, mesh);
        if (kind == EntityTemplate::Column) {
            DirectX::XMStoreFloat4x4(&entity.local_basis, DirectX::XMMatrixScaling(.5F, 1.8F, .5F));
        } else if (kind == EntityTemplate::AreaLight || kind == EntityTemplate::SpotLight || kind == EntityTemplate::DirectionalLight) {
            DirectX::XMStoreFloat4x4(&entity.local_basis, forward_rotation(DirectX::XMVectorSet(0.0F, -1.0F, 0.0F, 0.0F)));
        }
    }
    entity.id = allocate_entity_id(document);
    return document.insert(std::move(entity));
}

EntityId create_entity(SceneDocument& document, assets::AssetDatabase& database, EntityTemplate kind, DirectX::XMFLOAT3 position) {
    if (kind == EntityTemplate::Environment && document.active_environment) {
        throw std::invalid_argument("This Scene already has an environment. Edit its Environment component or remove it first.");
    }
    auto const entity = create_entity(static_cast<EntityWorld&>(document), database, kind, position);
    if (kind == EntityTemplate::Environment) {
        document.active_environment = entity;
    }
    return entity;
}

EntityId duplicate_entity(EntityWorld& document, EntityId const root) {
    if (document.scene_projection || root >= first_inherited_entity_id) {
        throw std::invalid_argument("Duplicate an authored entity. Edit Source or Detach before duplicating an inherited entity.");
    }
    if (!document.contains(root)) {
        throw std::invalid_argument("Select an entity to duplicate.");
    }
    static_cast<void>(validate_graph(document));

    std::unordered_map<EntityId, std::vector<EntityId>> children;
    document.each<ParentComponent>([&](EntityId id, ParentComponent const& parent) {
        if (parent.entity) {
            children[parent.entity].push_back(id);
        }
    });
    std::vector<EntityId>                  subtree{root};
    std::unordered_map<EntityId, EntityId> remapping{{root, 0}};
    for (std::size_t index = 0; index < subtree.size(); ++index) {
        if (auto const found = children.find(subtree[index]); found != children.end()) {
            for (auto const child : found->second) {
                remapping.emplace(child, 0);
                subtree.push_back(child);
            }
        }
    }

    std::unordered_set<std::string_view> names;
    document.each<NameComponent>([&](EntityId, NameComponent const& name) { names.insert(name.value); });
    auto const& source_name = document.get<NameComponent>(root).value;
    auto const  base_name = std::format("{} Copy", source_name.empty() ? std::string_view("Entity") : std::string_view(source_name));
    auto        copy_name = base_name;
    for (std::size_t suffix = 2; names.contains(copy_name); ++suffix) {
        copy_name = std::format("{} {}", base_name, suffix);
    }

    auto staged = document;
    staged.reserve(staged.size() + subtree.size());
    // Allocate the complete mapping before inserting: document order need not place
    // parents before children. Keep the copies in the source's document order.
    for (auto const id : document.entities()) {
        if (auto const found = remapping.find(id); found != remapping.end()) {
            found->second = allocate_entity_id(staged);
        }
    }
    for (auto const id : document.entities()) {
        auto const found = remapping.find(id);
        if (found == remapping.end()) {
            continue;
        }
        auto copy = document.record(id);
        copy.id = found->second;
        remap_component_entities(copy.components, remapping);
        if (auto const parent = remapping.find(copy.parent); parent != remapping.end()) {
            copy.parent = parent->second;
        }
        if (id == root) {
            copy.name = copy_name;
        }
        // Override paths identify source entities, so copy them unchanged. The new
        // instance ID gives its resolved members independent identities.
        staged.insert(std::move(copy));
    }
    static_cast<void>(validate_graph(staged));
    auto const copied_root = remapping.at(root);
    document = std::move(staged);
    return copied_root;
}

EntityId place_asset(EntityWorld& document, assets::AssetDatabase const& database, assets::AssetId id, DirectX::XMFLOAT3 position) {
    auto const* record = database.find(id);
    if (record == nullptr) {
        throw std::invalid_argument("Unknown asset ID.");
    }
    if (assets::has_mesh_geometry(record->kind())) {
        if (record->get<assets::StaticMeshAsset>()->terrain) {
            if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z)) {
                throw std::invalid_argument("Terrain position must be finite.");
            }
            EntityRecord terrain{.name = record->name, .position = position, .id = allocate_entity_id(document)};
            terrain.components.terrain = TerrainComponent{.surface = {.mesh = id}};
            return document.insert(std::move(terrain));
        }
        return place_mesh(document, id, record->name, position);
    }
    if (record->kind() == assets::AssetKind::Scene) {
        return place_scene_instance(document, database, id, position);
    }
    throw std::invalid_argument("Select a Static Mesh or Scene to place.");
}

EntityId place_asset(SceneDocument& document, assets::AssetDatabase const& database, assets::AssetId id, DirectX::XMFLOAT3 position) {
    return place_asset(static_cast<EntityWorld&>(document), database, id, position);
}

bool assign_entity_mesh(EntityWorld& document, assets::AssetDatabase const& database, EntityId const entity, assets::AssetId const mesh) {
    auto const* component = document.try_get<StaticMeshComponent>(entity);
    auto const* record = database.find(mesh);
    if (!component || record == nullptr || record->kind() != assets::AssetKind::StaticMesh) {
        throw std::invalid_argument("Assign a mesh asset to an attached Static Mesh component.");
    }
    if (component->mesh == mesh) {
        return false;
    }
    document.patch<StaticMeshComponent>(entity, [&](auto& value) {
        value.mesh = mesh;
        value.materials.clear();
    });
    return true;
}

bool assign_entity_environment_texture(EntityWorld& document, assets::AssetDatabase const& database, EntityId const entity,
                                       assets::AssetId const texture) {
    auto const* component = document.try_get<Environment>(entity);
    auto const* record = database.find(texture);
    if (!component || (texture && (record == nullptr || record->kind() != assets::AssetKind::EnvironmentTexture))) {
        throw std::invalid_argument("Assign an Environment Texture asset to an attached Environment component.");
    }
    if (component->texture == texture && component->sky_source() == EnvironmentSource::Texture) {
        return false;
    }
    document.patch<Environment>(entity, [&](auto& value) {
        // Avoid exposing a default playback clock when switching to an HDRI.
        // A procedural texture without a clock evaluates the same fixed noon.
        if (value.sky_source() == EnvironmentSource::ProceduralAtmosphere && value.sky_clock == SkyClock{}) {
            value.sky_clock.reset();
        }
        value.texture = texture;
        value.source = EnvironmentSource::Texture;
    });
    return true;
}

void set_scene_environment(SceneDocument& document, assets::AssetDatabase const& database, Environment environment) {
    validate_environment(environment);
    if (environment.texture) {
        if (auto const* record = database.find(environment.texture);
            record == nullptr || record->kind() != assets::AssetKind::EnvironmentTexture) {
            throw std::invalid_argument("Select an environment texture asset.");
        }
    }
    if (authored_environment(document) != nullptr) {
        document.set<Environment>(document.active_environment, std::move(environment));
    } else if (environment != Environment{}) {
        EntityRecord entity;
        entity.name = "Environment";
        entity.id = allocate_entity_id(document);
        entity.components.environment = environment;
        document.active_environment = document.insert(std::move(entity));
    }
}

void replace_scene_graph(assets::AssetDatabase& database, assets::AssetId id, EntityWorld graph) {
    auto const* record = database.find(id);
    if (record == nullptr || record->kind() != assets::AssetKind::Scene) {
        throw std::invalid_argument("Select a Scene.");
    }
    auto next = *record->get<assets::SceneAsset>();
    static_cast<EntityWorld&>(next.graph) = std::move(graph);
    validate_authored_scene(next.graph, database);
    database.replace(id, std::move(next));
}

bool asset_edit_requires_graph(AssetEdit const& edit) {
    using enum AssetOperation;
    switch (edit.operation) {
        case Create:
            return edit.kind == assets::AssetKind::Scene;
        case UpdateSceneFromSelection:
        case CreateSlotInstance:
        case AssignMaterial:
            return true;
        default:
            return false;
    }
}

AssetEditResult apply_asset_edit(EntityWorld& document, assets::AssetDatabase& database, AssetEdit const& edit) {
    using enum AssetOperation;
    switch (edit.operation) {
        case Create:
            if (edit.kind == assets::AssetKind::Scene) {
                return {.selected = database.create(edit.value.value_or(""), capture_scene(document, edit.entity), L"Scenes")};
            }
            break;
        case UpdateSceneFromSelection: {
            replace_scene_graph(database, edit.asset, capture_subgraph(document, edit.entity));
            return {.selected = edit.asset};
        }
        case CreateSlotInstance:
        case AssignMaterial: {
            auto const* mesh = entity_mesh(document, database, edit.entity);
            if (mesh == nullptr) {
                throw std::invalid_argument("Select an entity with a surface material slot.");
            }
            auto const& slot = edit.property;
            if (std::ranges::find(mesh->slots, slot, &assets::MaterialSlot::identifier) == mesh->slots.end()) {
                throw std::invalid_argument("The material slot is missing.");
            }
            auto        material = edit.asset;
            auto const* record = database.find(material);
            if ((material || edit.operation == CreateSlotInstance) &&
                (record == nullptr ||
                 (record->kind() != assets::AssetKind::Material && record->kind() != assets::AssetKind::MaterialInstance))) {
                throw std::invalid_argument("Select a Material or Material Instance for the slot.");
            }
            if (edit.operation == CreateSlotInstance) {
                material = database.create(edit.value.value_or(""), assets::MaterialInstanceAsset{.parent = edit.asset}, L"Materials");
            }
            set_material_slot(document, edit.entity, slot, material);
            return {.selected = material, .affects_world = true, .level_changed = true};
        }
        case Delete:
            if (std::ranges::contains(graph_asset_references(document), edit.asset)) {
                throw std::invalid_argument("Remove the asset's entity references before deleting it.");
            }
            break;
        default:
            break;
    }
    return apply_asset_edit(database, edit);
}

AssetEditResult apply_asset_edit(assets::AssetDatabase& database, AssetEdit const& edit) {
    using enum AssetOperation;
    if (asset_edit_requires_graph(edit)) {
        throw std::invalid_argument("This asset edit requires an entity graph.");
    }
    auto const* record = database.find(edit.asset);
    if (record == nullptr && edit.operation != Create) {
        throw std::invalid_argument("Unknown asset ID.");
    }
    AssetEditResult result{.selected = edit.asset};
    auto const      value = edit.value.value_or("");
    switch (edit.operation) {
        case Create:
            if (edit.kind == assets::AssetKind::Material) {
                result.selected = database.create(value, assets::MaterialAsset{}, L"Materials");
            } else if (edit.kind == assets::AssetKind::MaterialInstance) {
                result.selected = database.create(value, assets::MaterialInstanceAsset{.parent = edit.reference}, L"Materials");
            } else if (edit.kind == assets::AssetKind::Terrain) {
                result.selected = create_terrain_asset(database, value);
            } else if (edit.kind == assets::AssetKind::EnvironmentTexture && edit.property == "sky") {
                result.selected = create_sky_asset(database, value);
            } else {
                throw std::invalid_argument("Import meshes and textures from source.");
            }
            break;
        case Duplicate:
            result.selected = database.duplicate(edit.asset, value);
            break;
        case Rename:
            database.rename(edit.asset, value);
            break;
        case Move: {
            auto const folder = std::u8string(value.begin(), value.end());
            database.move(edit.asset, std::filesystem::path(folder));
            break;
        }
        case Delete:
            database.erase(edit.asset);
            result.selected = {};
            break;
        case SetMaterialParent: {
            auto const* asset = record->get<assets::MaterialInstanceAsset>();
            if (asset == nullptr) {
                throw std::runtime_error("Select a material instance.");
            }
            auto instance = *asset;
            instance.parent = edit.reference;
            database.replace(edit.asset, std::move(instance));
            result.affects_world = true;
            break;
        }
        case SetMaterialParameter:
            result.changed = database.set_material_parameter(edit.asset, edit.property,
                                                             edit.value ? std::optional<std::string_view>(value) : std::nullopt);
            result.affects_world = true;
            break;
        case SetMaterialTexture: {
            auto const binding = edit.texture ? edit.texture
                                 : edit.value ? std::optional(assets::AssetTextureBinding{.texture = edit.reference})
                                              : std::nullopt;
            database.set_material_texture(edit.asset, edit.property, binding);
            result.affects_world = true;
            break;
        }
        case SetMeshSlotMaterial: {
            auto const* asset = record->get<assets::StaticMeshAsset>();
            if (asset == nullptr) {
                throw std::runtime_error("Select a static mesh.");
            }
            auto       mesh = *asset;
            auto const slot = std::ranges::find(mesh.slots, edit.property, &assets::MaterialSlot::identifier);
            if (slot == mesh.slots.end()) {
                throw std::invalid_argument("The material slot is no longer on this mesh.");
            }
            if (slot->material == edit.reference) {
                return {.selected = edit.asset, .changed = false};
            }
            slot->material = edit.reference;
            database.replace(edit.asset, std::move(mesh));
            result.affects_world = true;
            break;
        }
        case SetMeshCollision: {
            auto const* asset = record->get<assets::StaticMeshAsset>();
            if (asset == nullptr) {
                throw std::runtime_error("Select a mesh and a collision mode.");
            }
            if (asset->collision == edit.collision) {
                return {.selected = edit.asset, .changed = false};
            }
            auto mesh = *asset;
            mesh.collision = edit.collision;
            database.replace(edit.asset, std::move(mesh));
            break;
        }
        case SetMeshBuildSetting: {
            auto const* asset = record->get<assets::StaticMeshAsset>();
            if (asset == nullptr) {
                throw std::invalid_argument("Select a Static Mesh asset.");
            }
            auto mesh = *asset;
            if (edit.property == "geometry.weld_vertices") {
                if (edit.value && value != "true" && value != "false") {
                    throw std::invalid_argument("Enter true or false.");
                }
                bool const weld = value == "true";
                if (weld == mesh.weld_vertices) {
                    return {.selected = edit.asset, .changed = false};
                }
                mesh.weld_vertices = weld;
            } else if (edit.property == "collision.bounds_padding_m") {
                auto const padding = edit.value ? parse_distance_meters(value) : 0.F;
                if (padding == mesh.collision_padding_m) {
                    return {.selected = edit.asset, .changed = false};
                }
                mesh.collision_padding_m = padding;
            } else {
                throw std::invalid_argument("Unknown mesh build setting.");
            }
            database.replace(edit.asset, std::move(mesh));
            break;
        }
        case SetTerrainParameter:
        case SculptTerrain:
        case ImportTerrainHeightmap:
        case BakeTerrainMesh:
        case SetTerrainPaintMaterial:
        case ImportTerrainPaintWeights:
            return edit_terrain_asset(database, edit);
        case SetSkyParameter:
            return edit_sky_asset(database, edit);
        case SetTextureColorSpace:
        case SetTextureCompression:
        case SetTextureLimit:
        case SetTextureMipmaps: {
            auto const* asset = record->get<assets::Texture2DAsset>();
            if (asset == nullptr) {
                throw std::runtime_error("Select a Texture 2D asset.");
            }
            auto texture = *asset;
            if (edit.operation == SetTextureColorSpace) {
                if (value == "srgb") {
                    texture.color_space = assets::TextureColorSpace::SRgb;
                } else if (value == "linear") {
                    texture.color_space = assets::TextureColorSpace::Linear;
                } else if (value == "automatic") {
                    texture.color_space = assets::TextureColorSpace::Automatic;
                } else {
                    throw std::invalid_argument("Expected automatic, srgb, or linear.");
                }
            } else if (edit.operation == SetTextureLimit) {
                static constexpr std::array limits{0U, 256U, 512U, 1024U, 2048U, 4096U, 8192U};
                auto const                  found = std::ranges::find_if(limits, [&](auto n) { return std::to_string(n) == value; });
                if (found == limits.end())
                    throw std::invalid_argument("Unknown texture size limit.");
                texture.max_dimension = *found;
            } else if (edit.operation == SetTextureCompression) {
                texture.compression_override = value != "automatic";

                using enum assets::TextureCompression;
                if (value == "automatic")
                    assets::apply_texture_import_policy(texture, texture.group);
                else if (value == "none") {
                    texture.compression = None;
                } else if (value == "bc1") {
                    texture.compression = BC1;
                } else if (value == "bc3") {
                    texture.compression = BC3;
                } else if (value == "bc5") {
                    texture.compression = BC5;
                } else if (value == "bc7") {
                    texture.compression = BC7;
                } else {
                    throw std::invalid_argument("Expected none, bc1, bc3, bc5, or bc7.");
                }
                if (texture.compression != None) {
                    if (auto const [width, height] = platform::texture_image_dimensions(texture.image->bytes());
                        width % 4U != 0U || height % 4U != 0U) {
                        throw std::invalid_argument("Block compression needs width and height divisible by four.");
                    }
                    if (assets::requires_linear_slot(texture.compression) && texture.color_space == assets::TextureColorSpace::SRgb) {
                        throw std::invalid_argument("BC4 or BC5 needs a linear or automatic color space.");
                    }
                }
            } else if (value == "true" || value == "false") {
                texture.generate_mips = value == "true";
            } else {
                throw std::invalid_argument("Mip generation expects true or false.");
            }
            if (edit.operation == SetTextureLimit || edit.operation == SetTextureColorSpace)
                assets::apply_texture_import_policy(texture, texture.group);
            if (assets::requires_linear_slot(texture.compression) && texture.color_space == assets::TextureColorSpace::SRgb) {
                throw std::invalid_argument("BC4 or BC5 needs a linear or automatic color space.");
            }
            database.replace(edit.asset, std::move(texture));
            result.affects_world = true;
            break;
        }
        case UpdateSceneFromSelection:
        case CreateSlotInstance:
        case AssignMaterial:
            throw std::invalid_argument("This asset edit requires an entity graph.");
    }
    return result;
}
} // namespace tajs::scene
