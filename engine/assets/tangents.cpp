#include "engine/assets/mesh_asset.h"
#include "engine/platform/import_scratch.h"
#include <mikktspace.h>
#include <numeric>
#include <stdexcept>
#include <cmath>
namespace tajs::assets {
namespace {
struct Corners {
    MeshAsset const&                           mesh;
    platform::ScratchVector<DirectX::XMFLOAT4> frames;
    static Corners& data(SMikkTSpaceContext const* ctx) { return *static_cast<Corners*>(ctx->m_pUserData); }
    static MeshVertex const& vertex(SMikkTSpaceContext const* ctx, int face, int corner) {
        auto const& m = data(ctx).mesh;
        return m.vertices[m.indices[face * 3 + corner]];
    }
};
}
void generate_tangents(MeshAsset& mesh) {
    using namespace DirectX;
    for (auto& v : mesh.vertices) {
        auto n = XMLoadFloat3(&v.normal);
        auto axis = std::abs(v.normal.y) < .9F ? XMVectorSet(0, 1, 0, 0) : XMVectorSet(1, 0, 0, 0);
        XMStoreFloat4(&v.tangent, XMVectorSetW(XMVector3Normalize(XMVector3Cross(axis, n)), 1));
    }
    if (mesh.topology != MeshTopology::Triangles || !(mesh.texcoord_mask & (1U << mesh.tangent_texcoord)) || mesh.indices.empty())
        return;
    if (mesh.indices.size() > INT_MAX / 4 || mesh.indices.size() % 3)
        throw std::invalid_argument("Invalid tangent corner count");
    for (auto index : mesh.indices)
        if (index >= mesh.vertices.size())
            throw std::invalid_argument("Invalid tangent index");
    Corners              input{mesh, platform::ScratchVector<XMFLOAT4>(mesh.indices.size())};
    SMikkTSpaceInterface api{};
    api.m_getNumFaces = [](auto ctx) { return static_cast<int>(Corners::data(ctx).frames.size() / 3); };
    api.m_getNumVerticesOfFace = [](auto, int) { return 3; };
    api.m_getPosition = [](auto ctx, float* out, int f, int c) {
        auto v = Corners::vertex(ctx, f, c).position;
        out[0] = v.x;
        out[1] = v.y;
        out[2] = v.z;
    };
    api.m_getNormal = [](auto ctx, float* out, int f, int c) {
        auto v = Corners::vertex(ctx, f, c).normal;
        out[0] = v.x;
        out[1] = v.y;
        out[2] = v.z;
    };
    api.m_getTexCoord = [](auto ctx, float* out, int f, int c) {
        auto const& v = Corners::vertex(ctx, f, c);
        auto        uv = Corners::data(ctx).mesh.tangent_texcoord ? v.uv1 : v.uv;
        out[0] = uv.x;
        out[1] = uv.y;
    };
    api.m_setTSpaceBasic = [](auto ctx, float const* t, float sign, int f, int c) {
        Corners::data(ctx).frames[f * 3 + c] = {t[0], t[1], t[2], sign};
    };
    SMikkTSpaceContext context{&api, &input};
    if (!genTangSpaceDefault(&context))
        throw std::runtime_error("MikkTSpace generation failed");
    auto const            original = mesh.vertices.size();
    std::vector<unsigned> sources(original), next(original, UINT_MAX);
    std::iota(sources.begin(), sources.end(), 0U);
    std::vector<bool> assigned(original);
    for (size_t i = 0; i < mesh.indices.size(); ++i) {
        auto&      index = mesh.indices[i];
        auto const source = index;
        auto       frame = input.frames[i];
        auto const n = XMLoadFloat3(&mesh.vertices[index].normal);
        auto const t = XMLoadFloat4(&frame);
        if (!(XMVectorGetX(XMVector3LengthSq(t)) > .99F && std::abs(XMVectorGetX(XMVector3Dot(t, n))) < .001F))
            continue;
        if (assigned[index]) {
            while (!XMVector4Equal(XMLoadFloat4(&mesh.vertices[index].tangent), t)) {
                if (next[index] == UINT_MAX) {
                    next[index] = static_cast<unsigned>(mesh.vertices.size());
                    mesh.vertices.push_back(mesh.vertices[source]);
                    sources.push_back(source);
                    next.push_back(UINT_MAX);
                    index = next[index];
                    break;
                }
                index = next[index];
            }
        }
        assigned[source] = true;
        mesh.vertices[index].tangent = frame;
    }
    if (original != sources.size())
        remap_mesh_deformation(mesh, sources);
}
}
