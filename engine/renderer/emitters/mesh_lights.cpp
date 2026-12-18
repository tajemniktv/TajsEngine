#include "engine/renderer/emitters/mesh_lights.h"

#include <cmath>

namespace tajs::renderer {
std::vector<MeshLight> build_mesh_lights(std::span<scene::EvaluatedStaticMeshSection const> const sections) {
    using namespace DirectX;
    std::vector<MeshLight> lights;
    std::vector<double>    cumulative;
    double                 total = 0;
    for (std::size_t row = 0; row < sections.size(); ++row) {
        auto const& section = sections[row];
        auto const& material = section.material;
        // Unlit, null and coated emitters retain continuation sampling.
        // Mask and emission textures are evaluated at the actual sampled hit.
        if (!section.readers.rays || !section.mesh || section.mesh->topology != assets::MeshTopology::Triangles ||
            section.mesh->shading == assets::MeshShading::Unlit || material.unlit || material.null_interface || material.coat > 0) {
            continue;
        }
        double const luminance = static_cast<double>(material.emission_strength) * scene::rec709_luminance(material.emission);
        if (!(luminance > 0) || !std::isfinite(luminance)) {
            continue;
        }
        auto const& mesh = *section.mesh;
        auto const  transform = XMLoadFloat4x4(&section.transform);
        for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
            auto const   a = XMLoadFloat3(&mesh.vertices.at(mesh.indices[i]).position);
            auto const   b = XMLoadFloat3(&mesh.vertices.at(mesh.indices[i + 1]).position);
            auto const   c = XMLoadFloat3(&mesh.vertices.at(mesh.indices[i + 2]).position);
            auto const   ab = XMVector3TransformNormal(XMVectorSubtract(b, a), transform);
            auto const   ac = XMVector3TransformNormal(XMVectorSubtract(c, a), transform);
            double const area = 0.5 * XMVectorGetX(XMVector3Length(XMVector3Cross(ab, ac)));
            if (!(area > 0) || !std::isfinite(area)) {
                continue;
            }
            MeshLight light{};
            XMStoreFloat3(&light.origin, XMVector3TransformCoord(a, transform));
            XMStoreFloat3(&light.edge_ab, ab);
            XMStoreFloat3(&light.edge_ac, ac);
            light.instance = static_cast<std::uint32_t>(row);
            light.source_triangle = static_cast<std::uint32_t>(i / 3);
            total += area * luminance;
            cumulative.push_back(total);
            lights.push_back(light);
        }
    }

    // Sample exactly the same discrete 24-bit uniform grid as path_random.
    // An interval too small to represent gets no light samples and keeps
    // full weight on continuation. Never divide by an idealized source PMF.
    constexpr double bins = 16777216.0;
    std::size_t      count = 0;
    for (std::size_t i = 0; i < lights.size(); ++i) {
        float const cdf = static_cast<float>(std::round(cumulative[i] / total * bins) / bins);
        if (cdf > (count ? lights[count - 1].cdf : 0.F)) {
            lights[count] = lights[i];
            lights[count].cdf = cdf;
            ++count;
        }
    }
    lights.resize(count);
    return lights;
}
} // namespace tajs::renderer
