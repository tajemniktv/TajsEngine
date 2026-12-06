#include "engine/scene/component_edit.h"

#include <algorithm>
#include <stdexcept>

namespace tajs::scene
    {
    namespace
        {
        template <class Component> void apply(std::optional <Component> & value, ComponentOperation operation, Component initial)
            {
            if (operation == ComponentOperation::Remove)
                {
                value . reset();
                }
            else if (operation == ComponentOperation::Attach)
                {
                value = std::move(initial);
                }
            else if (!value)
                {
                throw std::invalid_argument("Attach the component before making it active.");
                }
            }

        void update_selection(EntityId & active, EntityId const entity, ComponentOperation operation)
            {
            if (operation == ComponentOperation::Activate)
                {
                active = entity;
                }
            else if (operation == ComponentOperation::Remove && active == entity)
                {
                active = 0U;
                }
            }
        } // namespace

    void edit_entity_component(
            LevelDocument &               document,
            EntityId const                entity,
            ComponentOperation            operation,
            std::string_view const        kind,
            assets::AssetId const         reference,
            std::filesystem::path const & source
            )
        {
        auto const found = std::ranges::find(document . objects, entity, &SceneObject::id);
        if (found == document . objects . end() || entity == 0U)
            {
            throw std::invalid_argument("Select a scene entity.");
            }
        auto & object = *found;
        auto & parts  = object . components;

        if (kind == "camera")
            {
            apply(parts . camera, operation, Camera{});
            update_selection(document . active_camera, entity, operation);
            }
        else if (kind == "environment")
            {
            apply(parts . environment, operation, Environment{});
            update_selection(document . active_environment, entity, operation);
            }
        else if (kind == "collider")
            {
            if (operation == ComponentOperation::Activate)
                {
                throw std::invalid_argument("Colliders have no active scene slot.");
                }
            apply(parts . collider, operation, ColliderComponent{});
            }
        else if (kind == "script")
            {
            if (operation == ComponentOperation::Activate || (operation == ComponentOperation::Attach && source . empty()))
                {
                throw std::invalid_argument("Attaching a script requires an authored source path.");
                }
            apply(
                  parts . script,
                  operation,
                  ScriptComponent{source . empty() ? source : std::filesystem::absolute(source) . lexically_normal()}
                 );
            }
        else if (kind == "static-mesh")
            {
            if (operation == ComponentOperation::Activate || (operation == ComponentOperation::Attach && !reference))
                {
                throw std::invalid_argument("Attaching a Static Mesh component requires a Static Mesh asset.");
                }
            if (operation == ComponentOperation::Remove && !parts . static_mesh)
                {
                return;
                }
            if (operation == ComponentOperation::Attach && parts . static_mesh && parts . static_mesh -> mesh == reference)
                {
                return;
                }
            if (operation == ComponentOperation::Attach && parts . static_mesh)
                {
                parts . static_mesh -> mesh = reference;
                parts . static_mesh -> materials . clear();
                }
            else
                {
                apply(parts . static_mesh, operation, StaticMeshComponent{.mesh = reference, .materials = {}});
                }
            }
        else if (kind == "point-light" || kind == "spot-light" || kind == "directional-light")
            {
            auto const type = kind == "point-light" ? LightKind::Point : kind == "spot-light" ? LightKind::Spot : LightKind::Directional;
            if (operation == ComponentOperation::Activate && (!parts . light || parts . light -> kind != LightKind::Directional ||
                                                              type != LightKind::Directional))
                {
                throw std::invalid_argument("Only an attached directional light can be the scene sun.");
                }
            LocalLight properties;
            if (type == LightKind::Directional)
                {
                properties . intensity = default_directional_intensity;
                }
            apply(parts . light, operation, LightComponent{.kind = type, .properties = properties});
            if (document . active_sun == entity && (!parts . light || parts . light -> kind != LightKind::Directional))
                {
                document . active_sun = 0U;
                }
            if (operation == ComponentOperation::Activate)
                {
                document . active_sun = entity;
                }
            }
        else
            {
            throw std::invalid_argument("Unknown entity component.");
            }
        }
    } // namespace tajs::scene
