#include "engine/assets/collision.h"
#include "engine/assets/collision_shape.h"
#include "engine/assets/decomposition.h"
#include "engine/assets/derived_data.h"
#include <Jolt/Core/StreamIn.h>
#include <Jolt/Core/StreamOut.h>
#include <array>
#include <cstring>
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
    // One millimetre can erase visible detail on hand-sized props.
    // Keep an absolute floor for Jolt's hull construction tolerance.
    AABox bounds;
    for (auto const& point : points) {
        bounds.Encapsulate(point);
    }
    ConvexHullShapeSettings settings(points, 0);
    settings.mHullTolerance = std::clamp(.004F * bounds.GetSize().ReduceMax(), .0004F, settings.mHullTolerance);
    return checked(settings.Create());
}

RefConst<Shape> build_shape(SharedCollision mode, std::span<StaticMeshPrimitive const> sources) {
    RefConst<Shape>       shape;
    TriangleList          triangles;
    std::vector<XMFLOAT3> points;
    bool const            convex = mode == SharedCollision::ConvexHull || mode == SharedCollision::Compound;
    for (auto const& source : sources) {
        auto mesh = source.mesh;
        if (mesh->topology != assets::MeshTopology::Triangles || mesh->indices.empty())
            continue;
        if (mesh->indices.size() % 3 || std::ranges::any_of(mesh->indices, [&](auto i) { return i >= mesh->vertices.size(); }))
            throw std::invalid_argument("Invalid collision indices.");
        if (mode == SharedCollision::SimplifiedMesh || (mode == SharedCollision::Compound && mesh->indices.size() > 196608))
            mesh = simplified(mesh);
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
            return nullptr;
        shape = checked(MeshShapeSettings(triangles).Create());
    } else {
        if (points.empty())
            return nullptr;
        std::vector<std::vector<XMFLOAT3>> parts;
        if (mode == SharedCollision::Compound)
            parts = decompose(points);
        else
            parts.push_back(std::move(points));
        if (parts.empty())
            throw std::invalid_argument("No valid convex parts.");

        StaticCompoundShapeSettings compound;
        for (auto const& part : parts) {
            auto leaf = hull(part);
            if (parts.size() == 1)
                shape = leaf;
            else
                compound.AddShape(Vec3::sZero(), Quat::sIdentity(), leaf);
        }
        if (parts.size() > 1)
            shape = checked(compound.Create());
    }

    return shape;
}

// Jolt's binary shape tree is a disposable local cache product. It never
// enters the native asset, import provenance, scene manifest or bulk store.
struct ShapeWriter final : StreamOut {
    std::vector<std::uint8_t> bytes;
    void WriteBytes(void const* src, size_t size) override {
        if (size) {
            auto begin = static_cast<std::uint8_t const*>(src);
            bytes.insert(bytes.end(), begin, begin + size);
        }
    }
    bool IsFailed() const override { return false; }
};
struct ShapeReader final : StreamIn {
    std::span<std::uint8_t const> bytes;
    void ReadBytes(void* dst, size_t size) override {
        if (size > bytes.size()) {
            throw std::invalid_argument("Incomplete collision product.");
        }
        if (size) {
            std::memcpy(dst, bytes.data(), size);
            bytes = bytes.subspan(size);
        }
    }
    bool IsEOF() const override { return false; }
    bool IsFailed() const override { return false; }
};

RefConst<Shape> mesh_shape(SharedCollision mode, std::span<StaticMeshPrimitive const> sources, bool regenerate) {
    auto const options = derived_data_options();
    if (!options.enabled || !options.budget_bytes) {
        return build_shape(mode, sources);
    }
    // Position, topology and primitive boundaries affect the cook. Materials,
    // UVs, shading attributes and instance transforms do not.
    ShapeWriter input;
    size_t      input_size = 0;
    for (auto const& source : sources) {
        if (source.mesh->topology == MeshTopology::Triangles && !source.mesh->indices.empty()) {
            input_size += 2 * sizeof(std::uint64_t) + source.mesh->vertices.size() * sizeof(XMFLOAT3) +
                          source.mesh->indices.size() * sizeof(unsigned);
        }
    }
    input.bytes.reserve(input_size);
    for (auto const& source : sources) {
        auto const& mesh = *source.mesh;
        if (mesh.topology != MeshTopology::Triangles || mesh.indices.empty()) {
            continue;
        }
        input.Write(static_cast<std::uint64_t>(mesh.vertices.size()));
        for (auto const& vertex : mesh.vertices) {
            input.Write(vertex.position);
        }
        input.Write(static_cast<std::uint64_t>(mesh.indices.size()));
        input.WriteBytes(mesh.indices.data(), mesh.indices.size() * sizeof(unsigned));
    }
    if (input.bytes.empty()) {
        return nullptr;
    }
    constexpr std::array<std::string_view, 3> dependencies{
#ifdef JPH_USE_AVX2
        "avx2",
#else
        "baseline",
#endif
        "meshoptimizer-9e1f07b159d3cb777f1c67ed31fc11fd117986f4",
#if defined(__clang__)
        "clang-cl-" __clang_version__
#else
        "msvc"
#endif
    };
    std::array<std::uint64_t, 3> settings{static_cast<std::uint64_t>(mode), JPH_VERSION_ID, _MSC_FULL_VER};
    DerivedDataKey const         key{.product = "collision-shape",
                                     .builder_version = 2,
                                     .input = input.bytes,
                                     .settings = {reinterpret_cast<std::uint8_t const*>(settings.data()), sizeof(settings)},
                                     .dependency_versions = dependencies};
    RefConst<Shape>              built;
    auto                         data = derived_bytes(
        key, options,
        [&] {
            built = build_shape(mode, sources);
            ShapeWriter stream;
            if (built) {
                Shape::ShapeToIDMap    shapes;
                Shape::MaterialToIDMap materials;
                built->SaveWithChildren(stream, shapes, materials);
            }
            return std::move(stream.bytes);
        },
        regenerate);
    if (built || data.empty()) {
        return built;
    }
    ShapeReader stream;
    stream.bytes = data;
    Shape::IDToShapeMap    shapes;
    Shape::IDToMaterialMap materials;
    auto                   restored = checked(Shape::sRestoreWithChildren(stream, shapes, materials));
    if (!restored || !stream.bytes.empty()) {
        throw std::invalid_argument("Invalid cached collision shape.");
    }
    return restored;
}

Collision cook(bool regenerate, SharedCollision mode, float padding, std::vector<assets::StaticMeshPrimitive> const& sources) {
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
    AABox bounds;
    for (auto const& source : sources) {
        if (!source.mesh) {
            throw std::invalid_argument("Missing collision mesh.");
        }
        // Cut terrain chunks can intentionally keep their vertices and lose
        // all indices. Empty chunks must not contribute phantom boxes.
        if (!source.mesh->indices.empty()) {
            if (source.mesh->vertices.empty()) {
                throw std::invalid_argument("Missing collision vertices.");
            }
            bounds.Encapsulate(AABox(vec(source.mesh->min), vec(source.mesh->max)));
        }
    }
    if (!bounds.IsValid()) {
        return {};
    }
    if (mode == SharedCollision::Bounds || mode == SharedCollision::Sphere) {
        auto const lo = bounds.mMin, hi = bounds.mMax;
        auto       center = lo * .5F + hi * .5F;
        auto       half = hi * .5F - lo * .5F + Vec3::sReplicate(padding);
        if (half.IsNaN() || !std::isfinite(half.ReduceMax()) || half.ReduceMin() < 0)
            throw std::invalid_argument("Invalid collider extent.");
        RefConst<Shape> leaf;
        if (mode == SharedCollision::Bounds) {
            half = Vec3::sMax(half, Vec3::sReplicate(.001F));
            leaf = new BoxShape(half, 0.F);
        } else {
            float radius = .001F;
            for (auto const& source : sources) {
                if (!source.mesh->indices.empty()) {
                    for (auto const& vertex : source.mesh->vertices) {
                        radius = std::max(radius, (vec(vertex.position) - center).Length() + padding);
                    }
                }
            }
            if (!std::isfinite(radius))
                throw std::invalid_argument("Invalid sphere radius.");
            leaf = new SphereShape(radius);
        }
        surface(*result, *leaf, center);
        shape = new RotatedTranslatedShape(center, Quat::sIdentity(), leaf);
        result->dynamic = true;
    } else {
        shape = mesh_shape(mode, sources, regenerate);
        if (!shape) {
            return {};
        }
        if (mode == SharedCollision::MeshTriangles) {
            for (auto const& source : sources) {
                if (source.mesh->topology == MeshTopology::Triangles && !source.mesh->indices.empty()) {
                    geometry.triangles.push_back(source);
                }
            }
        } else if (shape->GetSubType() == EShapeSubType::StaticCompound) {
            auto const& compound = static_cast<StaticCompoundShape const&>(*shape);
            result->parts = compound.GetNumSubShapes();
            result->dynamic = true;
            for (auto const& part : compound.GetSubShapes()) {
                // All leaves were built in the same asset-local coordinates.
                surface(*result, *part.mShape, Vec3::sZero());
                result->dynamic &= part.mShape->GetVolume() > 1.e-10F;
            }
        } else {
            surface(*result, *shape, Vec3::sZero());
            result->dynamic = mode != SharedCollision::SimplifiedMesh && shape->GetVolume() > 1.e-10F;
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
        bool                             regenerate;
        float                            padding;
        SharedCollision                  mode;
        std::vector<StaticMeshPrimitive> sources;
        std::promise<Collision>          promise;
        CollisionFuture                  future = promise.get_future().share();
        std::once_flag                   started;
        void execute() noexcept {
            std::call_once(started, [this] {
                try {
                    promise.set_value(cook(regenerate, mode, padding, sources));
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
    entry->regenerate = regenerate;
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
