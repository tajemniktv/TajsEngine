#include "engine/assets/collision.h"
#include "engine/assets/collision_shape.h"
#include "engine/assets/decomposition.h"
#include "engine/core/tasks.h"
#include "engine/core/diagnostics/diagnostics.h"
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <meshoptimizer.h>
#include <algorithm>
#include <cmath>

namespace tajs::assets {
using namespace JPH;
using DirectX::XMFLOAT3;
using assets::SharedCollision;
void initialize_jolt() {
    static std::once_flag once;
    std::call_once(once, [] {
        RegisterDefaultAllocator();
        Factory::sInstance = new Factory();
        RegisterTypes();
    });
}

namespace {
Vec3 vec(XMFLOAT3 p) { return {p.x, p.y, p.z}; }
XMFLOAT3 xyz(Vec3Arg p) { return {p.GetX(), p.GetY(), p.GetZ()}; }

RefConst<Shape> checked(Shape::ShapeResult const& result) {
    if (result.HasError())
        throw std::invalid_argument(std::string("Collision cook failed: ") + result.GetError().c_str());
    return result.Get();
}

// Use Jolt's actual leaf surfaces for query, navigation and preview geometry.
void surface(CookedCollision& result, Shape const& leaf, Vec3Arg offset) {
    auto                       mesh = std::make_shared<assets::MeshAsset>();
    Shape::GetTrianglesContext context;
    leaf.GetTrianglesStart(context, AABox::sBiggest(), leaf.GetCenterOfMass() + offset, Quat::sIdentity(), Vec3::sReplicate(1));
    Float3 vertices[3 * 64];
    while (auto count = leaf.GetTrianglesNext(context, 64, vertices)) {
        for (int i = 0; i < count * 3; ++i) {
            auto p = Vec3(vertices[i]);
            mesh->indices.push_back(static_cast<unsigned>(mesh->vertices.size()));
            mesh->vertices.push_back({.position = xyz(p)});
            mesh->min = mesh->vertices.size() == 1 ? xyz(p) : xyz(Vec3::sMin(vec(mesh->min), p));
            mesh->max = mesh->vertices.size() == 1 ? xyz(p) : xyz(Vec3::sMax(vec(mesh->max), p));
        }
    }
    result.geometry.triangles.push_back({.mesh = std::move(mesh)});
}

std::shared_ptr<assets::MeshAsset const> simplified(std::shared_ptr<assets::MeshAsset const> const& mesh) {
    if (mesh->indices.size() < 96)
        return mesh;
    auto reduced = std::make_shared<assets::MeshAsset>();
    reduced->indices.resize(mesh->indices.size());
    auto const count = meshopt_simplify(reduced->indices.data(), mesh->indices.data(), mesh->indices.size(),
                                        &mesh->vertices.front().position.x, mesh->vertices.size(), sizeof(assets::MeshVertex),
                                        mesh->indices.size() / 12 * 3, .005F, meshopt_SimplifyLockBorder, nullptr);
    if (!count || count >= mesh->indices.size())
        return mesh;
    reduced->indices.resize(count);
    reduced->vertices.resize(mesh->vertices.size());
    reduced->vertices.resize(meshopt_optimizeVertexFetch(reduced->vertices.data(), reduced->indices.data(), count, mesh->vertices.data(),
                                                         mesh->vertices.size(), sizeof(assets::MeshVertex)));
    reduced->min = mesh->min;
    reduced->max = mesh->max;
    return reduced;
}

RefConst<Shape> hull(std::span<XMFLOAT3 const> vertices) {
    Array<Vec3> points;
    points.reserve(vertices.size());
    for (auto p : vertices)
        points.push_back(vec(p));
    if (points.size() < 3)
        throw std::invalid_argument("A collision hull needs at least three points.");
    return checked(ConvexHullShapeSettings(points, 0).Create());
}

Collision cook(SharedCollision mode, float padding, std::vector<assets::StaticMeshPrimitive> const& sources) {
    TAJS_PROFILE_SCOPE_CATEGORY("Collision cook", diagnostics::Category::Scene);
    if (mode == SharedCollision::None || sources.empty())
        return {};
    initialize_jolt();
    auto result = std::make_shared<CookedCollision>();
    auto native = std::make_shared<CollisionShape>();
    result->native = native;
    auto& shape = native->shape;
    auto& geometry = result->geometry;
    result->parts = 1;
    auto const first = sources.front().mesh;
    if (!first)
        throw std::invalid_argument("Missing collision mesh.");
    auto lo = vec(first->min), hi = vec(first->max);
    for (auto const& source : sources) {
        if (!source.mesh)
            throw std::invalid_argument("Missing collision mesh.");
        lo = Vec3::sMin(lo, vec(source.mesh->min));
        hi = Vec3::sMax(hi, vec(source.mesh->max));
    }
    if (mode == SharedCollision::Bounds || mode == SharedCollision::Sphere) {
        auto center = lo * .5F + hi * .5F;
        auto half = hi * .5F - lo * .5F + Vec3::sReplicate(padding);
        if (half.IsNaN() || !std::isfinite(half.ReduceMax()) || half.ReduceMin() < 0)
            throw std::invalid_argument("Invalid collider extent.");
        RefConst<Shape> leaf;
        if (mode == SharedCollision::Bounds) {
            half = Vec3::sMax(half, Vec3::sReplicate(.001F));
            leaf = new BoxShape(half, 0.F);
        } else {
            float radius = .001F;
            for (auto const& source : sources)
                for (auto const& vertex : source.mesh->vertices)
                    radius = std::max(radius, (vec(vertex.position) - center).Length() + padding);
            if (!std::isfinite(radius))
                throw std::invalid_argument("Invalid sphere radius.");
            leaf = new SphereShape(radius);
        }
        surface(*result, *leaf, center);
        shape = new RotatedTranslatedShape(center, Quat::sIdentity(), leaf);
        result->dynamic = true;
    } else {
        TriangleList          triangles;
        std::vector<XMFLOAT3> points;
        bool const            convex = mode == SharedCollision::ConvexHull || mode == SharedCollision::Compound;
        for (auto source : sources) {
            auto mesh = source.mesh;
            if (mesh->topology != assets::MeshTopology::Triangles || mesh->indices.empty())
                continue;
            if (mesh->indices.size() % 3 || std::ranges::any_of(mesh->indices, [&](auto i) { return i >= mesh->vertices.size(); }))
                throw std::invalid_argument("Invalid collision indices.");
            if (mode == SharedCollision::SimplifiedMesh || (mode == SharedCollision::Compound && mesh->indices.size() > 196608))
                mesh = simplified(mesh);
            if (!convex) {
                source.mesh = mesh;
                geometry.triangles.push_back(std::move(source));
            }
            for (size_t i = 0; i < mesh->indices.size(); i += 3) {
                auto  vertex = [&](size_t j) { return vec(mesh->vertices[mesh->indices[i + j]].position); };
                auto  a = vertex(0), b = vertex(1), c = vertex(2);
                float area = (b - a).Cross(c - a).LengthSq();
                if (!std::isfinite(area))
                    throw std::invalid_argument("Nonfinite collision triangle.");
                if (area <= 1.e-12F)
                    continue;
                if (convex)
                    points.insert(points.end(), {xyz(a), xyz(b), xyz(c)});
                else
                    triangles.emplace_back(a, b, c);
            }
        }
        if (!convex) {
            if (triangles.empty())
                return {};
            shape = checked(MeshShapeSettings(triangles).Create());
        } else {
            if (points.empty())
                return {};
            std::vector<std::vector<XMFLOAT3>> parts;
            if (mode == SharedCollision::Compound)
                parts = decompose(points);
            else
                parts.push_back(std::move(points));
            if (parts.empty())
                throw std::invalid_argument("No valid convex parts.");
            result->parts = static_cast<unsigned>(parts.size());
            result->dynamic = true;
            StaticCompoundShapeSettings compound;
            for (auto const& part : parts) {
                auto leaf = hull(part);
                surface(*result, *leaf, Vec3::sZero());
                result->dynamic &= leaf->GetVolume() > 1.e-10F;
                if (parts.size() == 1)
                    shape = leaf;
                else
                    compound.AddShape(Vec3::sZero(), Quat::sIdentity(), leaf);
            }
            if (parts.size() > 1)
                shape = checked(compound.Create());
        }
    }
    auto const box = shape->GetLocalBounds();
    geometry.minimum = xyz(box.mMin + shape->GetCenterOfMass());
    geometry.maximum = xyz(box.mMax + shape->GetCenterOfMass());
    return result;
}
}

std::optional<float> CookedCollision::cast(XMFLOAT3 origin, XMFLOAT3 delta) const {
    auto const&   shape = *native->shape;
    RayCastResult hit;
    if (shape.CastRay(RayCast(vec(origin) - shape.GetCenterOfMass(), vec(delta)), SubShapeIDCreator{}, hit))
        return hit.mFraction;
    return {};
}

struct CollisionCache {
    struct Entry {
        float                            padding;
        SharedCollision                  mode;
        std::vector<StaticMeshPrimitive> sources;
        std::promise<Collision>          promise;
        CollisionFuture                  future = promise.get_future().share();
        std::once_flag                   started;
        void execute() noexcept {
            std::call_once(started, [this] {
                try {
                    promise.set_value(cook(mode, padding, sources));
                } catch (...) {
                    promise.set_exception(std::current_exception());
                }
            });
        }
    };
    std::mutex             mutex;
    std::shared_ptr<Entry> shared, authored;
};
std::shared_ptr<CollisionCache> make_collision_cache() { return std::make_shared<CollisionCache>(); }

namespace {
std::shared_ptr<CollisionCache::Entry> entry_for(StaticMeshAsset const& asset, bool authored, bool regenerate, bool submit) {
    auto&            cache = *asset.collision_cache;
    std::scoped_lock lock(cache.mutex);
    auto             mode = authored ? SharedCollision::MeshTriangles : asset.collision;
    auto&            slot = authored && asset.collision != mode ? cache.authored : cache.shared;
    if (!regenerate && slot && slot->mode == mode && slot->padding == asset.collision_padding_m &&
        std::ranges::equal(slot->sources, asset.primitives, {}, &StaticMeshPrimitive::mesh, &StaticMeshPrimitive::mesh))
        return slot;
    auto entry = std::make_shared<CollisionCache::Entry>();
    entry->mode = mode;
    entry->padding = asset.collision_padding_m;
    entry->sources = asset.primitives;
    if (submit && !core::try_schedule(core::Priority::Background, [entry]() noexcept { entry->execute(); })) {
        entry->promise.set_exception(std::make_exception_ptr(std::runtime_error("Collision cooking queue is full.")));
        return entry;
    }
    slot = entry;
    return entry;
}
}
CollisionFuture request_collision(StaticMeshAsset const& asset, bool regenerate) {
    return entry_for(asset, false, regenerate, true)->future;
}
Collision require_collision(StaticMeshAsset const& asset, bool authored) {
    auto entry = entry_for(asset, authored, false, false);
    entry->execute();
    return entry->future.get();
}
}
