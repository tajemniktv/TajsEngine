#include "engine/physics/physics_world.h"

#include "engine/assets/asset_database.h"
#include "engine/core/diagnostics/diagnostics.h"
#include "engine/scene/scene_instances.h"
#include "engine/scene/world_cells.h"

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Body/BodyLockMulti.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/SoftBody/SoftBodyCreationSettings.h>
#include <Jolt/Physics/SoftBody/SoftBodyMotionProperties.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace tajs::physics {
namespace {
using namespace JPH;
using namespace DirectX;
constexpr ObjectLayer static_layer = 0;
// Cosmetic panels can drape over the static world without pushing players or rigid bodies.
constexpr ObjectLayer cloth_layer = 16;
class Layers final : public BroadPhaseLayerInterface {
public:
    uint GetNumBroadPhaseLayers() const override { return 2; }
    BroadPhaseLayer GetBroadPhaseLayer(ObjectLayer layer) const override { return BroadPhaseLayer(layer == static_layer ? 0 : 1); }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    char const* GetBroadPhaseLayerName(BroadPhaseLayer layer) const override { return layer == BroadPhaseLayer(0) ? "static" : "moving"; }
#endif
};
class PairFilter final : public ObjectLayerPairFilter {
public:
    PairFilter() {
        for (auto& row : enabled)
            row.fill(true);
        enabled[0][0] = false;
    }
    bool ShouldCollide(ObjectLayer a, ObjectLayer b) const override {
        if (a == cloth_layer || b == cloth_layer) {
            return a == static_layer || b == static_layer;
        }
        return a < 16 && b < 16 && enabled[a][b];
    }
    std::array<std::array<bool, 16>, 16> enabled{};
};
class BroadFilter final : public ObjectVsBroadPhaseLayerFilter {
public:
    bool ShouldCollide(ObjectLayer a, BroadPhaseLayer b) const override { return a != static_layer || b == BroadPhaseLayer(1); }
};
class TriggerListener final : public ContactListener {
public:
    std::unordered_map<uint32, TriggerId>             triggers;
    std::unordered_map<uint32, BodyId>                bodies;
    std::vector<TriggerEvent>                         events;
    std::unordered_map<SubShapeIDPair, std::uint64_t> contacts;
    std::unordered_map<std::uint64_t, unsigned>       counts;
    void record(SubShapeIDPair const& pair, bool entered) {
        auto a = pair.GetBody1ID();
        auto b = pair.GetBody2ID();
        auto trigger = triggers.find(a.GetIndexAndSequenceNumber());
        auto body = bodies.find(b.GetIndexAndSequenceNumber());
        if (trigger == triggers.end() || body == bodies.end()) {
            trigger = triggers.find(b.GetIndexAndSequenceNumber());
            body = bodies.find(a.GetIndexAndSequenceNumber());
        }
        if (trigger == triggers.end() || body == bodies.end())
            return;
        auto key = (std::uint64_t{trigger->second} << 32U) | body->second;
        if (entered) {
            if (contacts.emplace(pair, key).second && counts[key]++ == 0)
                events.push_back({trigger->second, body->second, true});
        } else if (auto it = contacts.find(pair); it != contacts.end()) {
            auto count = counts.find(it->second);
            if (--count->second == 0) {
                events.push_back({trigger->second, body->second, false});
                counts.erase(count);
            }
            contacts.erase(it);
        }
    }
    void OnContactAdded(Body const& a, Body const& b, ContactManifold const& manifold, ContactSettings&) override {
        record({a.GetID(), manifold.mSubShapeID1, b.GetID(), manifold.mSubShapeID2}, true);
    }
    void OnContactRemoved(SubShapeIDPair const& pair) override { record(pair, false); }
};
class CharacterTriggerListener final : public CharacterContactListener {
public:
    explicit CharacterTriggerListener(TriggerListener const& source) : triggers(source.triggers) {}
    std::unordered_map<uint32, TriggerId> const&             triggers;
    std::unordered_map<CharacterVirtual const*, CharacterId> characters;
    std::unordered_map<std::uint64_t, unsigned>              counts;
    std::vector<CharacterTriggerEvent>                       events;
    void record(CharacterVirtual const* character, JPH::BodyID body, bool entered) {
        auto t = triggers.find(body.GetIndexAndSequenceNumber());
        auto c = characters.find(character);
        if (t == triggers.end() || c == characters.end())
            return;
        auto key = (std::uint64_t{t->second} << 32U) | c->second;
        if (entered) {
            if (counts[key]++ == 0)
                events.push_back({t->second, c->second, true});
        } else if (auto it = counts.find(key); it != counts.end() && --it->second == 0) {
            events.push_back({t->second, c->second, false});
            counts.erase(it);
        }
    }
    void OnContactAdded(CharacterVirtual const* c, JPH::BodyID const& b, SubShapeID const&, RVec3Arg, Vec3Arg,
                        CharacterContactSettings&) override {
        record(c, b, true);
    }
    void OnContactRemoved(CharacterVirtual const* c, JPH::BodyID const& b, SubShapeID const&) override { record(c, b, false); }
};
Vec3 vector(XMFLOAT3 p) { return {p.x, p.y, p.z}; }
XMFLOAT3 point(RVec3Arg p) { return {static_cast<float>(p.GetX()), static_cast<float>(p.GetY()), static_cast<float>(p.GetZ())}; }
bool finite(XMFLOAT3 p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }
RefConst<Shape> box_shape(Vec3Arg half) {
    if (!std::isfinite(half.GetX()) || !std::isfinite(half.GetY()) || !std::isfinite(half.GetZ()) || half.ReduceMin() <= 0)
        throw std::invalid_argument("Invalid physics box extent.");
    return new BoxShape(half, std::min(cDefaultConvexRadius, half.ReduceMin()));
}
void initialize() {
    static std::once_flag once;
    std::call_once(once, [] {
        RegisterDefaultAllocator();
        Factory::sInstance = new Factory();
        RegisterTypes();
    });
}
XMFLOAT3 world_point(XMFLOAT3 p, FXMMATRIX transform) {
    XMFLOAT3 result;
    XMStoreFloat3(&result, XMVector3TransformCoord(XMLoadFloat3(&p), transform));
    if (!finite(result))
        throw std::invalid_argument("Nonfinite physics geometry.");
    return result;
}
scene::Bounds world_bounds(scene::Bounds bounds, FXMMATRIX matrix) {
    auto          origin = world_point(bounds.min, matrix);
    scene::Bounds result{origin, origin};
    for (unsigned i = 1; i < 8; ++i) {
        auto p = world_point(
            {i & 1 ? bounds.max.x : bounds.min.x, i & 2 ? bounds.max.y : bounds.min.y, i & 4 ? bounds.max.z : bounds.min.z}, matrix);
        result.min = {std::min(result.min.x, p.x), std::min(result.min.y, p.y), std::min(result.min.z, p.z)};
        result.max = {std::max(result.max.x, p.x), std::max(result.max.y, p.y), std::max(result.max.z, p.z)};
    }
    return result;
}
} // namespace

struct PhysicsWorld::Impl {
    struct Panel {
        scene::EntityId entity;
        JPH::BodyID     body;
        XMFLOAT3        wind_mps2;
    };
    struct Character {
        Ref<CharacterVirtual> value;
        CharacterSettings     settings;
        XMFLOAT3              velocity{};
    };
    assets::AssetDatabase                                         database;
    scene::ResolvedSceneGraph                                     resolved;
    scene::WorldCellIndex                                         cells;
    std::size_t                                                   budget;
    std::size_t                                                   resident_bytes = 0;
    std::unordered_set<scene::EntityId>                           excluded;
    bool                                                          selection_ready = false;
    Layers                                                        layers;
    PairFilter                                                    pair_filter;
    BroadFilter                                                   broad_filter;
    TempAllocatorImpl                                             allocator{16 * 1024 * 1024};
    JobSystemSingleThreaded                                       jobs{cMaxPhysicsJobs};
    TriggerListener                                               listener;
    CharacterTriggerListener                                      character_listener{listener};
    PhysicsSystem                                                 system;
    std::unordered_map<scene::EntityId, std::vector<JPH::BodyID>> statics;
    std::vector<JPH::BodyID>                                      bodies;
    std::vector<JPH::BodyID>                                      triggers;
    std::vector<Ref<Constraint>>                                  constraints;
    std::vector<Character>                                        characters;
    std::vector<Panel>                                            panels;

    Impl(scene::SceneDocument const& level, assets::AssetDatabase const& db, std::size_t cell_budget)
        : database(db), resolved(scene::resolve_scene_instances(level, database)), budget(cell_budget) {
        scene::evaluate_terrain_anchors(resolved.graph, database);
        resolved.foliage.insert(resolved.foliage.end(), level.foliage.begin(), level.foliage.end());
        cells = scene::index_world_cells(resolved.graph, database, resolved.foliage);
        system.Init(65536, 0, 65536, 10240, layers, broad_filter, pair_filter);
        system.SetContactListener(&listener);
    }
    ~Impl() {
        characters.clear();
        for (auto const& constraint : constraints)
            system.RemoveConstraint(constraint);
        constraints.clear();
        auto& api = system.GetBodyInterface();
        for (auto const& panel : panels) {
            api.RemoveBody(panel.body);
            api.DestroyBody(panel.body);
        }
        for (auto const& [id, list] : statics)
            for (auto body : list) {
                api.RemoveBody(body);
                api.DestroyBody(body);
            }
        for (auto body : bodies) {
            api.RemoveBody(body);
            api.DestroyBody(body);
        }
        for (auto body : triggers) {
            api.RemoveBody(body);
            api.DestroyBody(body);
        }
    }
    void build_panels(scene::EntityTransforms const& transforms) {
        auto const poses = scene::rest_cloth_panels(resolved.graph, transforms);
        panels.reserve(poses.size());
        for (auto const& pose : poses) {
            Ref<SoftBodySharedSettings> shared = new SoftBodySharedSettings();
            for (unsigned i = 0; i < scene::cloth_vertices; ++i) {
                auto const p = pose.offsets[i];
                shared->mVertices.emplace_back(Float3(p.x, p.y, p.z), Float3(0, 0, 0), i < scene::cloth_side ? 0.F : 1.F);
            }
            auto const& indices = scene::cloth_indices;
            for (std::size_t i = 0; i < indices.size(); i += 3) {
                shared->AddFace({indices[i], indices[i + 1], indices[i + 2]});
            }
            SoftBodySharedSettings::VertexAttributes const attributes;
            shared->CreateConstraints(&attributes, 1, SoftBodySharedSettings::EBendType::None);
            shared->Optimize();
            SoftBodyCreationSettings settings(shared, vector(pose.origin), Quat::sIdentity(), cloth_layer);
            settings.mUpdatePosition = false;
            settings.mAllowSleeping = false;
            settings.mNumIterations = 8;
            settings.mLinearDamping = 1.F;
            auto const body = system.GetBodyInterface().CreateAndAddSoftBody(settings, EActivation::Activate);
            if (body.IsInvalid()) {
                throw std::runtime_error("Physics body capacity exceeded while creating cloth.");
            }
            panels.push_back({pose.entity, body, pose.wind_mps2});
        }
    }
    void add(scene::EntityId id, RefConst<Shape> shape, RVec3Arg position, QuatArg rotation = Quat::sIdentity()) {
        auto& list = statics.at(id);
        list.reserve(list.size() + 1U);
        BodyCreationSettings settings(shape, position, rotation, EMotionType::Static, static_layer);
        auto                 body = system.GetBodyInterface().CreateAndAddBody(settings, EActivation::DontActivate);
        if (body.IsInvalid())
            throw std::runtime_error("Physics body capacity exceeded.");
        list.push_back(body);
    }
    void box(scene::EntityId id, scene::Bounds bounds) {
        auto const half =
            vector({(bounds.max.x - bounds.min.x) * .5F, (bounds.max.y - bounds.min.y) * .5F, (bounds.max.z - bounds.min.z) * .5F});
        if (half.GetX() <= 0 || half.GetY() <= 0 || half.GetZ() <= 0)
            return;
        add(id, box_shape(half), (vector(bounds.min) + vector(bounds.max)) * .5F);
    }
    void primitive(scene::EntityId id, scene::ColliderComponent const& collider, FXMMATRIX matrix) {
        auto const size = collider.dimensions_m;
        // Jolt's rigid transform requires orthogonal axes. A parent can introduce
        // shear through nonuniform scale, in which case retain the enclosing box.
        auto const fallback = [&] {
            box(id, world_bounds({{-.5F * size.x, -.5F * size.y, -.5F * size.z}, {.5F * size.x, .5F * size.y, .5F * size.z}}, matrix));
        };
        auto const sx = XMVectorGetX(XMVector3Length(matrix.r[0]));
        auto const sy = XMVectorGetX(XMVector3Length(matrix.r[1]));
        auto const sz = XMVectorGetX(XMVector3Length(matrix.r[2]));
        if (!(sx > 0 && sy > 0 && sz > 0) || !finite({sx, sy, sz})) {
            return fallback();
        }
        auto            x = matrix.r[0] / sx;
        auto const      y = matrix.r[1] / sy;
        auto const      z = matrix.r[2] / sz;
        constexpr float tolerance = 1.e-5F;
        if (std::abs(XMVectorGetX(XMVector3Dot(x, y))) > tolerance || std::abs(XMVectorGetX(XMVector3Dot(y, z))) > tolerance ||
            std::abs(XMVectorGetX(XMVector3Dot(z, x))) > tolerance) {
            return fallback();
        }
        auto const half = Vec3(size.x * sx, size.y * sy, size.z * sz) * .5F;
        auto const center = vector(world_point({}, matrix));
        if (collider.kind == scene::ColliderComponent::Kind::Sphere) {
            float const radius = half.ReduceMax();
            if (!(radius > 0) || !std::isfinite(radius) || radius - half.ReduceMin() > radius * tolerance) {
                return fallback();
            }
            add(id, new SphereShape(radius), center);
            return;
        }
        // The centered box is symmetric under reflection through its local axes.
        if (XMVectorGetX(XMVector3Dot(XMVector3Cross(x, y), z)) < 0) {
            x = -x;
        }
        XMFLOAT4 rotation;
        XMStoreFloat4(&rotation, XMQuaternionNormalize(XMQuaternionRotationMatrix(XMMATRIX(x, y, z, XMVectorSet(0, 0, 0, 1)))));
        add(id, box_shape(half), center, Quat(rotation.x, rotation.y, rotation.z, rotation.w));
    }
    void mesh(scene::EntityId id, assets::MeshAsset const& mesh, FXMMATRIX matrix) {
        if (mesh.topology != assets::MeshTopology::Triangles)
            return;
        TriangleList triangles;
        bool         reverse = XMVectorGetX(XMMatrixDeterminant(matrix)) < 0;
        for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            if (mesh.indices[i] >= mesh.vertices.size() || mesh.indices[i + 1] >= mesh.vertices.size() ||
                mesh.indices[i + 2] >= mesh.vertices.size())
                throw std::invalid_argument("Invalid physics mesh index.");
            auto a = vector(world_point(mesh.vertices[mesh.indices[i]].position, matrix));
            auto b = vector(world_point(mesh.vertices[mesh.indices[i + 1]].position, matrix));
            auto c = vector(world_point(mesh.vertices[mesh.indices[i + 2]].position, matrix));
            if ((b - a).Cross(c - a).LengthSq() <= 1.e-12F)
                continue;
            triangles.emplace_back(a, reverse ? c : b, reverse ? b : c);
        }
        if (triangles.empty())
            return;
        MeshShapeSettings settings(triangles);
        auto              result = settings.Create();
        if (result.HasError())
            throw std::runtime_error("Invalid physics mesh: " + std::string(result.GetError().c_str()));
        add(id, result.Get(), RVec3::sZero());
    }
    void build_entity(scene::EntityId id, scene::EntityTransforms const& transforms) {
        auto const& graph = resolved.graph;
        auto const* placement = scene::geometry_component(graph, id);
        auto const* collider = graph.try_get<scene::ColliderComponent>(id);
        if (!collider && (!placement || !placement->collision_enabled))
            return;
        auto matrix = transforms.world(transforms.index(id).value());
        if (collider && collider->kind != scene::ColliderComponent::Kind::Mesh) {
            primitive(id, *collider, matrix);
            return;
        }
        auto const* record = collider ? database.find(collider->mesh) : nullptr;
        auto const* asset =
            collider ? (record ? record->get<assets::StaticMeshAsset>() : nullptr) : scene::entity_mesh(graph, database, id);
        if (!asset || (!collider && asset->collision == assets::SharedCollision::None))
            return;
        if (!collider && asset->collision == assets::SharedCollision::Bounds) {
            if (auto collision = assets::shared_collision_geometry(*asset))
                box(id, world_bounds({collision->minimum, collision->maximum}, matrix));
            return;
        }
        for (auto const& primitive : asset->primitives)
            if (primitive.mesh)
                mesh(id, *primitive.mesh, matrix);
    }
};

PhysicsWorld::PhysicsWorld(scene::SceneDocument const& level, assets::AssetDatabase const& database, XMFLOAT3 focus, std::size_t budget) {
    initialize();
    impl_ = std::make_unique<Impl>(level, database, budget);
    update_streaming(focus);
}
PhysicsWorld::~PhysicsWorld() = default;
void PhysicsWorld::update_streaming(XMFLOAT3 focus) {
    if (!finite(focus))
        throw std::invalid_argument("Physics focus must be finite.");
    auto& p = *impl_;
    auto  selected = p.cells.select(focus, p.budget);
    if (p.selection_ready && p.excluded == selected.excluded)
        return;
    auto& api = p.system.GetBodyInterface();
    auto  transforms = scene::validate_graph(p.resolved.graph);
    if (!p.selection_ready) {
        p.build_panels(transforms);
    }
    std::vector<scene::EntityId> added;
    added.reserve(p.resolved.graph.entities().size());
    try {
        for (auto id : p.resolved.graph.entities())
            if (selected.contains(id) && !p.statics.contains(id)) {
                p.statics.emplace(id, std::vector<JPH::BodyID>{});
                added.push_back(id);
                p.build_entity(id, transforms);
            }
    } catch (...) {
        for (auto id : added) {
            for (auto body : p.statics.at(id)) {
                api.RemoveBody(body);
                api.DestroyBody(body);
            }
            p.statics.erase(id);
        }
        throw;
    }
    for (auto it = p.statics.begin(); it != p.statics.end();) {
        if (!selected.contains(it->first)) {
            for (auto body : it->second) {
                api.RemoveBody(body);
                api.DestroyBody(body);
            }
            it = p.statics.erase(it);
        } else
            ++it;
    }
    p.resident_bytes = selected.terrain_bytes;
    p.excluded = std::move(selected.excluded);
    p.selection_ready = true;
}
std::size_t PhysicsWorld::resident_terrain_bytes() const { return impl_->resident_bytes; }
std::vector<scene::ClothPose> PhysicsWorld::cloth_poses() const {
    std::vector<scene::ClothPose> poses;
    poses.reserve(impl_->panels.size());
    for (auto const& panel : impl_->panels) {
        BodyLockRead lock(impl_->system.GetBodyLockInterface(), panel.body);
        if (!lock.Succeeded()) {
            throw std::runtime_error("Missing cloth body during pose extraction.");
        }
        auto const& body = lock.GetBody();
        auto const& vertices = static_cast<SoftBodyMotionProperties const*>(body.GetMotionProperties())->GetVertices();
        auto&       pose = poses.emplace_back();
        pose.entity = panel.entity;
        pose.origin = point(body.GetPosition());
        pose.wind_mps2 = panel.wind_mps2;
        for (unsigned i = 0; i < scene::cloth_vertices; ++i) {
            pose.offsets[i] = point(vertices[i].mPosition);
        }
    }
    return poses;
}
void PhysicsWorld::set_layers_collide(CollisionLayer a, CollisionLayer b, bool enabled) {
    if (a >= 16 || b >= 16 || (a == 0 && b == 0))
        throw std::invalid_argument("Invalid physics layer pair.");
    auto& p = *impl_;
    p.pair_filter.enabled[a][b] = p.pair_filter.enabled[b][a] = enabled;
    // Re-evaluate existing contacts on the next step.
    for (auto body : p.bodies) {
        p.system.GetBodyInterface().InvalidateContactCache(body);
        p.system.GetBodyInterface().ActivateBody(body);
    }
    for (auto body : p.triggers)
        p.system.GetBodyInterface().InvalidateContactCache(body);
}
CharacterId PhysicsWorld::create_character(XMFLOAT3 foot, CharacterSettings settings) {
    if (!finite(foot) || settings.layer == 0 || settings.layer >= 16 || !std::isfinite(settings.height_m) || !(settings.radius_m > 0) ||
        !(settings.height_m > settings.radius_m * 2) || !(settings.step_m >= 0 && settings.step_m <= settings.height_m) ||
        !(settings.slope_degrees >= 0 && settings.slope_degrees < 85))
        throw std::invalid_argument("Invalid character settings.");
    CharacterVirtualSettings cs;
    cs.mMaxSlopeAngle = DegreesToRadians(settings.slope_degrees);
    cs.mEnhancedInternalEdgeRemoval = true;
    auto capsule = new CapsuleShape((settings.height_m - 2 * settings.radius_m) * .5F, settings.radius_m);
    cs.mShape = new RotatedTranslatedShape(Vec3(0, settings.height_m * .5F, 0), Quat::sIdentity(), capsule);
    cs.mSupportingVolume = Plane(Vec3::sAxisY(), -settings.radius_m);
    auto& p = *impl_;
    p.characters.push_back({new CharacterVirtual(&cs, vector(foot), Quat::sIdentity(), &p.system), settings, {}});
    auto id = static_cast<CharacterId>(p.characters.size() - 1);
    try {
        p.character_listener.characters.emplace(p.characters.back().value.GetPtr(), id);
    } catch (...) {
        p.characters.pop_back();
        throw;
    }
    p.characters.back().value->SetListener(&p.character_listener);
    return id;
}
void PhysicsWorld::set_character_velocity(CharacterId id, XMFLOAT3 velocity) {
    if (!finite(velocity))
        throw std::invalid_argument("Invalid character velocity.");
    impl_->characters.at(id).velocity = {velocity.x, 0, velocity.z};
}
XMFLOAT3 PhysicsWorld::character_position(CharacterId id) const { return point(impl_->characters.at(id).value->GetPosition()); }
bool PhysicsWorld::character_grounded(CharacterId id) const {
    return impl_->characters.at(id).value->GetGroundState() == CharacterBase::EGroundState::OnGround;
}
BodyId PhysicsWorld::create_dynamic_box(XMFLOAT3 center, XMFLOAT3 dimensions, float mass, CollisionLayer layer) {
    if (!finite(center) || !finite(dimensions) ||
        !(dimensions.x > 0 && dimensions.y > 0 && dimensions.z > 0 && std::isfinite(mass) && mass > 0) || layer == 0 || layer >= 16)
        throw std::invalid_argument("Invalid dynamic box.");
    BodyCreationSettings settings(box_shape(vector(dimensions) * .5F), vector(center), Quat::sIdentity(), EMotionType::Dynamic, layer);
    settings.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
    settings.mMassPropertiesOverride.mMass = mass;
    // Sleeping contacts are reported as removed by Jolt; keep sensor pairs observable.
    settings.mAllowSleeping = false;
    auto& p = *impl_;
    auto  body = p.system.GetBodyInterface().CreateAndAddBody(settings, EActivation::Activate);
    if (body.IsInvalid())
        throw std::runtime_error("Physics body capacity exceeded.");
    try {
        p.listener.bodies.emplace(body.GetIndexAndSequenceNumber(), static_cast<BodyId>(p.bodies.size()));
        try {
            p.bodies.push_back(body);
        } catch (...) {
            p.listener.bodies.erase(body.GetIndexAndSequenceNumber());
            throw;
        }
    } catch (...) {
        p.system.GetBodyInterface().RemoveBody(body);
        p.system.GetBodyInterface().DestroyBody(body);
        throw;
    }
    return static_cast<BodyId>(p.bodies.size() - 1);
}
void PhysicsWorld::set_body_velocity(BodyId id, XMFLOAT3 velocity) {
    if (!finite(velocity)) {
        throw std::invalid_argument("Invalid body velocity.");
    }
    impl_->system.GetBodyInterface().SetLinearVelocity(impl_->bodies.at(id), vector(velocity));
}
void PhysicsWorld::set_body_friction(BodyId id, float coefficient) {
    if (!std::isfinite(coefficient) || coefficient < 0) {
        throw std::invalid_argument("Invalid body friction.");
    }
    impl_->system.GetBodyInterface().SetFriction(impl_->bodies.at(id), coefficient);
}
XMFLOAT3 PhysicsWorld::body_velocity(BodyId id) const {
    return point(impl_->system.GetBodyInterface().GetLinearVelocity(impl_->bodies.at(id)));
}
XMFLOAT3 PhysicsWorld::body_position(BodyId id) const { return point(impl_->system.GetBodyInterface().GetPosition(impl_->bodies.at(id))); }
void PhysicsWorld::fix_bodies(BodyId first, BodyId second) {
    auto& p = *impl_;
    if (first == second)
        throw std::invalid_argument("A constraint requires two distinct bodies.");
    std::array         ids{p.bodies.at(first), p.bodies.at(second)};
    BodyLockMultiWrite lock(p.system.GetBodyLockInterface(), ids.data(), 2);
    auto*              a = lock.GetBody(0);
    auto*              b = lock.GetBody(1);
    if (!a || !b)
        throw std::runtime_error("Physics constraint body is unavailable.");
    FixedConstraintSettings settings;
    settings.mAutoDetectPoint = true;
    Ref<Constraint> constraint = settings.Create(*a, *b);
    p.constraints.push_back(constraint);
    p.system.AddConstraint(constraint);
}
TriggerId PhysicsWorld::create_trigger_box(XMFLOAT3 center, XMFLOAT3 dimensions) {
    if (!finite(center) || !finite(dimensions) || !(dimensions.x > 0 && dimensions.y > 0 && dimensions.z > 0))
        throw std::invalid_argument("Invalid physics trigger.");
    auto&                p = *impl_;
    BodyCreationSettings settings(box_shape(vector(dimensions) * .5F), vector(center), Quat::sIdentity(), EMotionType::Static,
                                  static_layer);
    settings.mIsSensor = true;
    auto body = p.system.GetBodyInterface().CreateAndAddBody(settings, EActivation::DontActivate);
    if (body.IsInvalid())
        throw std::runtime_error("Physics body capacity exceeded.");
    try {
        p.listener.triggers.emplace(body.GetIndexAndSequenceNumber(), static_cast<TriggerId>(p.triggers.size()));
        try {
            p.triggers.push_back(body);
        } catch (...) {
            p.listener.triggers.erase(body.GetIndexAndSequenceNumber());
            throw;
        }
    } catch (...) {
        p.system.GetBodyInterface().RemoveBody(body);
        p.system.GetBodyInterface().DestroyBody(body);
        throw;
    }
    return static_cast<TriggerId>(p.triggers.size() - 1);
}
std::vector<TriggerEvent> PhysicsWorld::take_trigger_events() { return std::exchange(impl_->listener.events, {}); }
std::vector<CharacterTriggerEvent> PhysicsWorld::take_character_trigger_events() {
    return std::exchange(impl_->character_listener.events, {});
}
void PhysicsWorld::step(float seconds) {
    if (!std::isfinite(seconds) || seconds <= 0 || seconds > .1F)
        throw std::invalid_argument("Invalid physics fixed step.");
    auto& p = *impl_;
    auto  gravity = p.system.GetGravity();
    for (auto& character : p.characters) {
        auto& c = *character.value;
        auto  velocity = c.GetLinearVelocity();
        if (c.GetGroundState() == CharacterBase::EGroundState::OnGround && velocity.GetY() < 0)
            velocity.SetY(0);
        c.SetLinearVelocity(Vec3(character.velocity.x, velocity.GetY(), character.velocity.z) + gravity * seconds);
        CharacterVirtual::ExtendedUpdateSettings update;
        update.mWalkStairsStepUp = Vec3(0, character.settings.step_m, 0);
        update.mStickToFloorStepDown = Vec3(0, -character.settings.step_m, 0);
        auto const layer = character.settings.layer;
        c.ExtendedUpdate(seconds, gravity, update, p.system.GetDefaultBroadPhaseLayerFilter(layer), p.system.GetDefaultLayerFilter(layer),
                         {}, {}, p.allocator);
    }
    for (auto const& panel : p.panels) {
        // Jolt distributes force over all vertices, including the fixed row.
        // The free vertices each have unit mass.
        p.system.GetBodyInterface().AddForce(panel.body, vector(panel.wind_mps2) * static_cast<float>(scene::cloth_vertices));
    }
    // Contact callbacks aggregate transitions in order. Keep sensor worlds
    // serial, as well as tiny worlds where dispatch costs more than the step.
    JobSystem*        jobs = &p.jobs;
    static std::mutex pool_mutex;
    std::unique_lock  lease(pool_mutex, std::defer_lock);
    if (p.triggers.empty() && (!p.panels.empty() || p.bodies.size() >= 64) && std::thread::hardware_concurrency() >= 8 &&
        lease.try_lock()) {
        // One process budget, even with multiple live worlds. The caller
        // participates at the barrier. A competing world never waits here.
        struct Pool {
            JobSystemThreadPool workers;
            Pool() {
                workers.SetThreadInitFunction([](int) { diagnostics::name_thread("Jolt physics"); });
                workers.Init(cMaxPhysicsJobs, cMaxPhysicsBarriers, 2);
            }
        };
        static Pool pool;
        jobs = &pool.workers;
    }
    TAJS_PROFILE_SCOPE_CATEGORY("Physics step", diagnostics::Category::Scene);
    if (p.system.Update(seconds, 1, &p.allocator, jobs) != EPhysicsUpdateError::None)
        throw std::runtime_error("Physics update capacity exceeded.");
}
} // namespace tajs::physics
