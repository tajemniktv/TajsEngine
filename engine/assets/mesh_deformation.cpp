#include "engine/assets/mesh_asset.h"

#include "engine/core/tasks.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace tajs::assets {
namespace {
using namespace DirectX;

bool finite(XMFLOAT3 const& value) { return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z); }

XMVECTOR normalize_or(FXMVECTOR vector, FXMVECTOR fallback) {
    float const length = XMVectorGetX(XMVector3LengthSq(vector));
    return std::isfinite(length) && length > 1e-20F ? vector / std::sqrt(length) : fallback;
}

void regenerate_frames(MeshAsset& mesh) {
    std::vector<XMFLOAT3> normal(mesh.vertices.size()), tangent(mesh.vertices.size()), bitangent(mesh.vertices.size());
    for (std::size_t triangle = 0; triangle < mesh.indices.size(); triangle += 3U) {
        auto const a = mesh.indices[triangle], b = mesh.indices[triangle + 1U], c = mesh.indices[triangle + 2U];
        auto const edge1 = XMLoadFloat3(&mesh.vertices[b].position) - XMLoadFloat3(&mesh.vertices[a].position);
        auto const edge2 = XMLoadFloat3(&mesh.vertices[c].position) - XMLoadFloat3(&mesh.vertices[a].position);
        auto const face = XMVector3Cross(edge1, edge2);
        auto const uv = [&](std::uint32_t index) {
            return mesh.tangent_texcoord == 0U ? mesh.vertices[index].uv : mesh.vertices[index].uv1;
        };
        auto const  uv0 = uv(a), uv1 = uv(b), uv2 = uv(c);
        float const u1 = uv1.x - uv0.x, v1 = uv1.y - uv0.y, u2 = uv2.x - uv0.x, v2 = uv2.y - uv0.y;
        float const determinant = u1 * v2 - u2 * v1;
        auto const  t = std::abs(determinant) > 1e-12F ? (edge1 * v2 - edge2 * v1) / determinant : XMVectorZero();
        auto const  bt = std::abs(determinant) > 1e-12F ? (edge2 * u1 - edge1 * u2) / determinant : XMVectorZero();
        for (auto const index : {a, b, c}) {
            XMStoreFloat3(&normal[index], XMLoadFloat3(&normal[index]) + face);
            XMStoreFloat3(&tangent[index], XMLoadFloat3(&tangent[index]) + t);
            XMStoreFloat3(&bitangent[index], XMLoadFloat3(&bitangent[index]) + bt);
        }
    }
    for (std::size_t index = 0; index < mesh.vertices.size(); ++index) {
        auto&      vertex = mesh.vertices[index];
        auto const n = normalize_or(XMLoadFloat3(&normal[index]), XMLoadFloat3(&vertex.normal));
        auto const initial = XMLoadFloat3(&tangent[index]);
        auto const fallback =
            normalize_or(XMVector3Cross(std::abs(XMVectorGetY(n)) < .9F ? XMVectorSet(0, 1, 0, 0) : XMVectorSet(1, 0, 0, 0), n),
                         XMVectorSet(1, 0, 0, 0));
        auto const t = normalize_or(initial - n * XMVector3Dot(n, initial), fallback);
        XMStoreFloat3(&vertex.normal, n);
        XMStoreFloat4(&vertex.tangent, t);
        vertex.tangent.w = XMVectorGetX(XMVector3Dot(XMVector3Cross(n, t), XMLoadFloat3(&bitangent[index]))) < 0 ? -1.0F : 1.0F;
    }
}
} // namespace

void remap_mesh_deformation(MeshAsset& mesh, std::span<std::uint32_t const> const source_vertices) {
    auto const remap = [&](auto& source) {
        if (source.empty()) {
            return;
        }
        auto previous = std::move(source);
        source.clear();
        source.reserve(source_vertices.size());
        for (auto const index : source_vertices) {
            source.push_back(previous.at(index));
        }
    };
    remap(mesh.skin_vertices);
    remap(mesh.previous_positions);
    for (auto& target : mesh.morph_targets) {
        remap(target.positions);
        remap(target.normals);
        remap(target.tangents);
    }
}

void validate_mesh_deformation(MeshAsset const& mesh) {
    if (mesh.skin_vertices.empty() != mesh.skin_influences.empty() ||
        (!mesh.skin_vertices.empty() && mesh.skin_vertices.size() != mesh.vertices.size())) {
        throw std::invalid_argument("Skin influence ranges must cover every mesh vertex.");
    }
    for (auto const& vertex : mesh.skin_vertices) {
        if (vertex.count == 0U || vertex.first > mesh.skin_influences.size() || vertex.count > mesh.skin_influences.size() - vertex.first) {
            throw std::invalid_argument("A mesh skin range is empty or out of bounds.");
        }
        double sum = 0;
        for (std::size_t offset = 0; offset < vertex.count; ++offset) {
            float const weight = mesh.skin_influences[vertex.first + offset].weight;
            if (!std::isfinite(weight) || weight < 0 || weight > 1) {
                throw std::invalid_argument("Skin weights must be finite and nonnegative.");
            }
            sum += weight;
        }
        if (std::abs(sum - 1.0) > 1e-4) {
            throw std::invalid_argument("A mesh vertex's skin weights must sum to one.");
        }
    }
    for (auto const& target : mesh.morph_targets) {
        for (auto const* stream : {&target.positions, &target.normals, &target.tangents}) {
            if ((!stream->empty() && stream->size() != mesh.vertices.size()) || !std::ranges::all_of(*stream, finite)) {
                throw std::invalid_argument("A morph delta stream must be finite and match its base vertices.");
            }
        }
    }
    if ((!mesh.previous_positions.empty() && mesh.previous_positions.size() != mesh.vertices.size()) ||
        !std::ranges::all_of(mesh.previous_positions, finite) || (mesh.previous_pose_valid && mesh.previous_positions.empty())) {
        throw std::invalid_argument("Previous-pose positions must be finite and match current vertex order.");
    }
}

void record_morph_pose(std::shared_ptr<MeshAsset> const& evaluated, std::shared_ptr<MeshAsset const> const& bind,
                       std::span<float const> weights, std::span<DirectX::XMFLOAT4X4 const> palette) {
    // Match the evaluated topology. Generated normal frames, morph-frame
    // deltas and non-affine palettes still use the CPU publication.
    if ((weights.empty() && palette.empty()) || weights.size() != bind->morph_targets.size() || bind->recompute_deformed_normals ||
        palette.empty() != bind->skin_vertices.empty() || (!palette.empty() && bind->skin_vertices.size() != bind->vertices.size()))
        return;
    for (auto const& matrix : palette)
        if (matrix._14 != 0.F || matrix._24 != 0.F || matrix._34 != 0.F || matrix._44 != 1.F)
            return;
    for (auto const& target : bind->morph_targets)
        if (target.positions.size() != bind->vertices.size() || !target.normals.empty() || !target.tangents.empty())
            return;
    evaluated->morph_pose =
        std::make_shared<MorphPose const>(MorphPose{evaluated, bind, {weights.begin(), weights.end()}, {palette.begin(), palette.end()}});
}

MeshAsset deform_mesh(MeshAsset const& source, std::span<float const> const morph_weights, std::span<XMFLOAT4X4 const> const joint_matrices,
                      MeshAsset const* previous_pose, XMFLOAT4X4 const* output_transform) {
    if (morph_weights.size() != source.morph_targets.size() ||
        (!joint_matrices.empty() && source.skin_vertices.size() != source.vertices.size())) {
        throw std::invalid_argument("A mesh pose disagrees with its morph target count or skin input.");
    }
    MeshAsset result{.vertices = source.vertices,
                     .indices = source.indices,
                     .min = source.min,
                     .max = source.max,
                     .source_mesh_name = source.source_mesh_name,
                     .source_primitive_index = source.source_primitive_index,
                     .source_name_unique = source.source_name_unique,
                     .texcoord_mask = source.texcoord_mask,
                     .tangent_texcoord = source.tangent_texcoord,
                     .skin_vertices = {},
                     .skin_influences = {},
                     .morph_targets = {},
                     .previous_positions = {},
                     .previous_pose_source = {}};
    result.deformation_active = true;
    result.topology = source.topology;
    result.shading = source.shading;
    result.previous_pose_valid =
        previous_pose != nullptr && previous_pose->vertices.size() == source.vertices.size() && previous_pose->indices == source.indices;
    if (result.previous_pose_valid) {
        result.previous_positions.reserve(source.vertices.size());
        for (auto const& vertex : previous_pose->vertices) {
            result.previous_positions.push_back(vertex.position);
        }
    }
    // Each lane owns a contiguous range through morph, skin and normalization.
    // Reducing in range order keeps results independent of worker completion order.
    struct RangeBounds {
        XMFLOAT3 minimum, maximum;
    };
    auto const deform = [&](std::size_t first, std::size_t last, RangeBounds& bounds) {
        for (std::size_t target = 0; target < morph_weights.size(); ++target) {
            auto const weight = morph_weights[target];
            if (!std::isfinite(weight)) {
                throw std::invalid_argument("Morph weights must be finite.");
            }
            if (weight == 0) {
                continue;
            }
            auto const& delta = source.morph_targets[target];
            for (std::size_t index = first; index < last; ++index) {
                auto& vertex = result.vertices[index];
                if (!delta.positions.empty()) {
                    XMStoreFloat3(&vertex.position, XMLoadFloat3(&vertex.position) + XMLoadFloat3(&delta.positions[index]) * weight);
                }
                if (!delta.normals.empty()) {
                    XMStoreFloat3(&vertex.normal, XMLoadFloat3(&vertex.normal) + XMLoadFloat3(&delta.normals[index]) * weight);
                }
                if (!delta.tangents.empty()) {
                    float const sign = vertex.tangent.w;
                    XMStoreFloat4(&vertex.tangent, XMLoadFloat4(&vertex.tangent) + XMLoadFloat3(&delta.tangents[index]) * weight);
                    vertex.tangent.w = sign;
                }
            }
        }
        auto minimum = XMVectorReplicate(std::numeric_limits<float>::infinity());
        auto maximum = XMVectorReplicate(-std::numeric_limits<float>::infinity());
        for (std::size_t index = first; index < last; ++index) {
            auto& vertex = result.vertices[index];
            auto  position = XMLoadFloat3(&vertex.position);
            auto  normal = XMLoadFloat3(&vertex.normal);
            auto  tangent = XMLoadFloat4(&vertex.tangent);
            if (!joint_matrices.empty() || output_transform) {
                auto matrix = XMMatrixIdentity();
                if (!joint_matrices.empty()) {
                    matrix = XMMATRIX(XMVectorZero(), XMVectorZero(), XMVectorZero(), XMVectorZero());
                    auto const range = source.skin_vertices[index];
                    for (std::size_t offset = 0; offset < range.count; ++offset) {
                        auto const influence = source.skin_influences.at(range.first + offset);
                        if (influence.joint >= joint_matrices.size()) {
                            throw std::invalid_argument("A vertex references a nonexistent skin joint.");
                        }
                        auto const weighted = XMLoadFloat4x4(&joint_matrices[influence.joint]);
                        for (unsigned row = 0; row < 4U; ++row) {
                            matrix.r[row] += weighted.r[row] * influence.weight;
                        }
                    }
                }
                if (output_transform) {
                    matrix *= XMLoadFloat4x4(output_transform);
                }
                position = XMVector3TransformCoord(position, matrix);
                auto const determinant = XMVectorGetX(XMMatrixDeterminant(matrix));
                // Cofactors remain defined for a rank-two affine transform, where
                // the surviving triangles still have a normal but no inverse exists.
                // Removing the determinant's magnitude preserves inverse-transpose
                // direction without dividing by a tiny or zero scale.
                XMMATRIX const cofactors{XMVector3Cross(matrix.r[1], matrix.r[2]), XMVector3Cross(matrix.r[2], matrix.r[0]),
                                         XMVector3Cross(matrix.r[0], matrix.r[1]), XMVectorSet(0, 0, 0, 1)};
                auto const     sign = determinant < 0 ? -1.0F : 1.0F;
                normal = XMVector3TransformNormal(normal, cofactors) * sign;
                tangent = XMVector3TransformNormal(tangent, matrix);
                vertex.tangent.w *= sign;
            }
            normal = normalize_or(normal, XMVectorSet(0, 1, 0, 0));
            auto const fallback = normalize_or(
                XMVector3Cross(std::abs(XMVectorGetY(normal)) < .9F ? XMVectorSet(0, 1, 0, 0) : XMVectorSet(1, 0, 0, 0), normal),
                XMVectorSet(1, 0, 0, 0));
            tangent = normalize_or(tangent - normal * XMVector3Dot(normal, tangent), fallback);
            float const sign = vertex.tangent.w;
            XMStoreFloat3(&vertex.position, position);
            XMStoreFloat3(&vertex.normal, normal);
            XMStoreFloat4(&vertex.tangent, tangent);
            vertex.tangent.w = sign;
            if (!finite(vertex.position) || !finite(vertex.normal)) {
                throw std::invalid_argument("Mesh deformation produced nonfinite geometry.");
            }
            minimum = XMVectorMin(minimum, position);
            maximum = XMVectorMax(maximum, position);
        }

        XMStoreFloat3(&bounds.minimum, minimum);
        XMStoreFloat3(&bounds.maximum, maximum);
    };
    auto const            size = result.vertices.size();
    constexpr std::size_t grain = 4096;
    auto const            count = std::min<std::size_t>(core::worker_count(), std::max<std::size_t>(1, size / grain));
    if (count == 1) {
        RangeBounds bounds;
        deform(0, size, bounds);
        result.min = bounds.minimum;
        result.max = bounds.maximum;
    } else {
        std::vector<RangeBounds> bounds(count);
        std::atomic_size_t       next{};
        core::parallel_invoke(static_cast<unsigned>(count), [&] {
            auto const slot = next.fetch_add(1, std::memory_order_relaxed);
            deform(slot * size / count, (slot + 1) * size / count, bounds[slot]);
        });
        auto minimum = XMLoadFloat3(&bounds.front().minimum);
        auto maximum = XMLoadFloat3(&bounds.front().maximum);
        for (std::size_t i = 1; i < count; ++i) {
            minimum = XMVectorMin(minimum, XMLoadFloat3(&bounds[i].minimum));
            maximum = XMVectorMax(maximum, XMLoadFloat3(&bounds[i].maximum));
        }
        XMStoreFloat3(&result.min, minimum);
        XMStoreFloat3(&result.max, maximum);
    }
    if (source.recompute_deformed_normals && source.topology == MeshTopology::Triangles) {
        regenerate_frames(result);
    }
    return result;
}
} // namespace tajs::assets
