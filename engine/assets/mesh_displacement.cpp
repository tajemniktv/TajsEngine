#include "engine/assets/mesh_displacement.h"

#include "engine/platform/hdr_image.h"
#include "engine/platform/image.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <limits>
#include <map>
#include <numeric>
#include <stdexcept>
#include <unordered_map>

namespace tajs::assets {
namespace {
using namespace DirectX;

struct HeightMap {
    std::vector<float> samples;
    unsigned           width = 0, height = 0;
};

HeightMap decode_height(TextureBinding const& binding) {
    HeightMap   result;
    auto const& bytes = binding.image->encoded;
    auto const  extract = [&](auto const& image, auto convert) {
        result.width = image.width;
        result.height = image.height;
        result.samples.reserve(image.pixels.size() / 4);
        for (std::size_t i = 0; i < image.pixels.size(); i += 4) {
            result.samples.push_back(convert(image.pixels[i]));
        }
    };
    if (platform::is_hdr_image(bytes)) {
        extract(platform::decode_hdr_image(bytes), [](float value) { return value; });
    } else {
        extract(platform::decode_texture_image(bytes), [&](std::uint8_t channel) {
            float const value = channel / 255.F;
            if (binding.color_space != TextureColorSpace::SRgb) {
                return value;
            }
            return value <= .04045F ? value / 12.92F : std::pow((value + .055F) / 1.055F, 2.4F);
        });
    }
    return result;
}

int address(int coordinate, unsigned extent, TextureAddress mode) {
    int const n = static_cast<int>(extent);
    if (mode == TextureAddress::Clamp) {
        return std::clamp(coordinate, 0, n - 1);
    }
    int const period = mode == TextureAddress::Mirror ? n * 2 : n;
    coordinate %= period;
    if (coordinate < 0) {
        coordinate += period;
    }
    return coordinate < n ? coordinate : period - coordinate - 1;
}

float sample_height(HeightMap const& map, TextureBinding const& binding, XMFLOAT2 uv) {
    auto const&  t = binding.transform;
    float const  c = std::cos(t.rotation), s = std::sin(t.rotation);
    double const u = static_cast<double>(uv.x) * t.scale[0], v = static_cast<double>(uv.y) * t.scale[1];
    auto const   bounded = [](double x, TextureAddress mode) {
        if (!std::isfinite(x)) {
            throw std::invalid_argument("Mesh displacement requires finite texture coordinates.");
        }
        return mode == TextureAddress::Clamp ? std::clamp(x, 0., 1.) : std::fmod(x, 2.);
    };
    bool const   nearest = binding.sampling.magnification == TextureFilter::Nearest;
    double const x = bounded(c * u - s * v + t.offset[0], binding.address_u) * map.width - (nearest ? 0. : .5);
    double const y = bounded(s * u + c * v + t.offset[1], binding.address_v) * map.height - (nearest ? 0. : .5);
    int const    ix = static_cast<int>(std::floor(x)), iy = static_cast<int>(std::floor(y));
    auto const   read = [&](int px, int py) {
        auto const row = static_cast<std::size_t>(address(py, map.height, binding.address_v));
        auto const column = static_cast<std::size_t>(address(px, map.width, binding.address_u));
        return map.samples[row * map.width + column];
    };
    if (nearest) {
        return read(ix, iy);
    }
    float const fx = static_cast<float>(x - ix), fy = static_cast<float>(y - iy);
    return std::lerp(std::lerp(read(ix, iy), read(ix + 1, iy), fx), std::lerp(read(ix, iy + 1), read(ix + 1, iy + 1), fx), fy);
}

MeshVertex interpolate(MeshVertex const& a, MeshVertex const& b) {
    auto       left = std::bit_cast<std::array<float, 18>>(a);
    auto const right = std::bit_cast<std::array<float, 18>>(b);
    for (std::size_t i = 0; i < left.size(); ++i) {
        left[i] = std::midpoint(left[i], right[i]);
    }
    auto vertex = std::bit_cast<MeshVertex>(left);
    vertex.tangent.w = a.tangent.w;
    return vertex;
}

void subdivide(MeshAsset& mesh) {
    std::vector<unsigned> indices;
    indices.reserve(mesh.indices.size() * 4);
    std::unordered_map<std::uint64_t, unsigned> edges;
    auto const                                  split = [&](unsigned a, unsigned b) {
        if (b < a) {
            std::swap(a, b);
        }
        auto const key = (std::uint64_t{a} << 32U) | b;
        auto const [entry, added] = edges.try_emplace(key, static_cast<unsigned>(mesh.vertices.size()));
        if (added) {
            mesh.vertices.push_back(interpolate(mesh.vertices.at(a), mesh.vertices.at(b)));
        }
        return entry->second;
    };
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        auto const a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
        auto const ab = split(a, b), bc = split(b, c), ca = split(c, a);
        indices.insert(indices.end(), {a, ab, ca, ab, b, bc, ca, bc, c, ab, bc, ca});
    }
    mesh.indices = std::move(indices);
}

void update_frames(MeshAsset& mesh) {
    std::vector<XMFLOAT3> sums(mesh.vertices.size());
    for (std::size_t i = 0; i < mesh.indices.size(); i += 3) {
        auto const a = mesh.indices[i], b = mesh.indices[i + 1], c = mesh.indices[i + 2];
        auto const p = XMLoadFloat3(&mesh.vertices[a].position);
        auto const cross = XMVector3Cross(XMLoadFloat3(&mesh.vertices[b].position) - p, XMLoadFloat3(&mesh.vertices[c].position) - p);
        for (auto index : {a, b, c}) {
            auto const normal = XMLoadFloat3(&mesh.vertices[index].normal);
            auto const oriented = XMVectorGetX(XMVector3Dot(normal, cross)) < 0 ? -cross : cross;
            XMStoreFloat3(&sums[index], XMLoadFloat3(&sums[index]) + oriented);
        }
    }
    for (std::size_t i = 0; i < mesh.vertices.size(); ++i) {
        auto&      vertex = mesh.vertices[i];
        auto const sum = XMLoadFloat3(&sums[i]);
        if (XMVectorGetX(XMVector3LengthSq(sum)) > 1e-20F) {
            auto const n = XMVector3Normalize(sum);
            auto const t = XMLoadFloat4(&vertex.tangent);
            auto const tangent = XMVector3Normalize(t - n * XMVector3Dot(t, n));
            XMStoreFloat3(&vertex.normal, n);
            XMStoreFloat4(&vertex.tangent, XMVectorSetW(tangent, vertex.tangent.w));
        }
    }
}
} // namespace

std::shared_ptr<MeshAsset const> build_displaced_mesh(MeshAsset const& source, TextureBinding const& height, float scale_m, unsigned steps,
                                                      DirectX::XMFLOAT4X4 const& placement, std::size_t byte_budget) {
    if (!height.image || !std::isfinite(scale_m) || scale_m == 0 || steps == 0 || steps > 6 || height.texcoord > 1 ||
        (source.texcoord_mask & (1U << height.texcoord)) == 0 || source.topology != MeshTopology::Triangles || source.indices.empty() ||
        source.indices.size() % 3 != 0 || source.deformation_active || !source.skin_vertices.empty() || !source.skin_influences.empty() ||
        !source.morph_targets.empty() || !source.previous_positions.empty()) {
        return {};
    }
    constexpr std::size_t max_triangles = 262144;
    auto const            multiplier = 1U << (2U * steps);
    if (source.indices.size() / 3 > max_triangles / multiplier || source.vertices.size() > 3 * max_triangles) {
        return {};
    }
    auto const index_bytes = source.indices.size() * multiplier * sizeof(unsigned);
    if (index_bytes > byte_budget || source.vertices.size() > (byte_budget - index_bytes) / sizeof(MeshVertex)) {
        return {};
    }
    auto const world = XMLoadFloat4x4(&placement);
    auto const determinant = XMVectorGetX(XMMatrixDeterminant(world));
    if (!std::isfinite(determinant) || determinant == 0) {
        return {};
    }
    auto const inverse = XMMatrixInverse(nullptr, world);
    auto const normal_matrix = XMMatrixTranspose(inverse);
    auto       mesh = std::make_shared<MeshAsset>(source);
    for (unsigned i = 0; i < steps; ++i) {
        subdivide(*mesh);
        if (mesh->vertices.size() > (byte_budget - index_bytes) / sizeof(MeshVertex)) {
            return {};
        }
    }
    auto const map = decode_height(height);
    struct Group {
        XMFLOAT3 delta{};
        unsigned count = 0;
    };
    // UV or normal discontinuities require distinct shading vertices. Move
    // coincident corners of this section together to avoid opening seams.
    std::map<std::array<float, 3>, Group> groups;
    for (auto const& vertex : mesh->vertices) {
        auto const p = vertex.position;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) {
            return {};
        }
        auto const n = XMVector3TransformNormal(XMLoadFloat3(&vertex.normal), normal_matrix);
        if (!(XMVectorGetX(XMVector3LengthSq(n)) > 0)) {
            return {};
        }
        float const distance = scale_m * sample_height(map, height, height.texcoord ? vertex.uv1 : vertex.uv);
        auto const  delta = XMVector3TransformNormal(XMVector3Normalize(n) * distance, inverse);
        auto&       group = groups[{p.x, p.y, p.z}];
        XMStoreFloat3(&group.delta, XMLoadFloat3(&group.delta) + delta);
        ++group.count;
    }
    auto minimum = XMVectorReplicate(std::numeric_limits<float>::max());
    auto maximum = -minimum;
    for (auto& vertex : mesh->vertices) {
        auto&       p = vertex.position;
        auto const& group = groups.at({p.x, p.y, p.z});
        auto const  shifted = XMLoadFloat3(&p) + XMLoadFloat3(&group.delta) / static_cast<float>(group.count);
        if (XMVector3IsInfinite(shifted) || XMVector3IsNaN(shifted)) {
            return {};
        }
        XMStoreFloat3(&p, shifted);
        minimum = XMVectorMin(minimum, shifted);
        maximum = XMVectorMax(maximum, shifted);
    }
    XMStoreFloat3(&mesh->min, minimum);
    XMStoreFloat3(&mesh->max, maximum);
    update_frames(*mesh);
    mesh->vertices.shrink_to_fit();
    return mesh;
}
} // namespace tajs::assets
