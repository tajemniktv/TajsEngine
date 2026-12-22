#include "tests/support/environment.h"
#include "engine/assets/canonical_mesh.h"
#include "engine/assets/canonical_mesh_codec.h"
#include <sstream>
#include "engine/assets/pbrt.h"
#include "engine/assets/density_grid.h"
#include "engine/assets/absorption_spectrum.h"
#include "engine/assets/pbrt_spectrum.h"
#include "engine/assets/ply.h"
#include "engine/assets/native_import.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/platform/hdr_image.h"
#include "engine/platform/image.h"
#include "engine/platform/pfm_image.h"
#include "engine/project/project_authoring.h"
#include "engine/scene/components.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <set>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;
using Path = std::filesystem::path;
using tajs::test::require;
void write(Path const& path, std::string_view value) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(value.data(), static_cast<std::streamsize>(value.size()));
    file.close();
    require(static_cast<bool>(file), "Could not write PBRT fixture.");
}
std::span<std::uint8_t const> bytes(std::string_view value) { return {reinterpret_cast<std::uint8_t const*>(value.data()), value.size()}; }
template <class F> void rejects(F&& operation, std::string_view expected) {
    try {
        operation();
    } catch (std::exception const& error) {
        require(std::string_view(error.what()).find(expected) != std::string_view::npos,
                std::string("Rejection must identify the malformed source contract: ") + error.what());
        return;
    }
    throw std::runtime_error("Malformed PBRT/PLY/PFM input was accepted.");
}
void frames(assets::ModelSource const& source) {
    for (auto const& mesh : source.meshes) {
        require(!mesh->vertices.empty() && !mesh->indices.empty() && mesh->indices.size() % 3 == 0,
                "Shapes need nonempty complete triangles.");
        for (auto const& vertex : mesh->vertices) {
            auto const n = vertex.normal;
            auto const t = vertex.tangent;
            require(std::abs(n.x * n.x + n.y * n.y + n.z * n.z - 1) < .0001F && std::abs(t.x * t.x + t.y * t.y + t.z * t.z - 1) < .0001F &&
                        std::abs(n.x * t.x + n.y * t.y + n.z * t.z) < .0001F && std::abs(t.w) == 1,
                    "Imported vertices need orthonormal tangent frames.");
        }
    }
}
void verify_hair(Path const& root) {
    auto const file = root / "hair.pbrt";
    write(file, R"(WorldBegin
Texture "brown" "float" "constant" "float value" .5
MakeNamedMaterial "Curl" "string type" "hair" "texture eumelanin" "brown" "float pheomelanin" .2
NamedMaterial "Curl"
Shape "sphere"
Material "hair" "rgb sigma_a" [.1 2 3] "float eumelanin" 9 "rgb reflectance" [1 1 1]
    "float alpha" -5 "float beta_m" .15 "float beta_n" .65 "float eta" 1.6
Shape "sphere"
Material "hair" "rgb reflectance" [.5 1 0] "float pheomelanin" 1
Shape "sphere"
Material "hair" "rgb color" [.5 1 0]
Shape "sphere"
Material "hair" "float beta_m" 0 "float beta_n" 2
Shape "sphere"
Material "diffuse"
Shape "sphere"
)");
    auto const source = assets::load_pbrt(file);
    ASSERT_EQ(source.material_sources.size(), 6U);
    auto const& curl = *source.material_sources[0].surface;
    EXPECT_TRUE(curl.hair);
    EXPECT_FALSE(curl.double_sided);
    EXPECT_FLOAT_EQ(curl.index_of_refraction, 1.55F);
    EXPECT_FLOAT_EQ(curl.hair_alpha_degrees, 2.F);
    EXPECT_FLOAT_EQ(curl.hair_beta_m, .3F);
    EXPECT_FLOAT_EQ(curl.hair_beta_n, .3F);
    EXPECT_FLOAT_EQ(curl.hair_absorption.x, .2469F);
    EXPECT_FLOAT_EQ(curl.hair_absorption.y, .4285F);
    EXPECT_FLOAT_EQ(curl.hair_absorption.z, .895F);
    auto const& sigma = *source.material_sources[1].surface;
    EXPECT_FLOAT_EQ(sigma.hair_absorption.x, .1F);
    EXPECT_FLOAT_EQ(sigma.hair_absorption.y, 2.F);
    EXPECT_FLOAT_EQ(sigma.hair_absorption.z, 3.F);
    EXPECT_FLOAT_EQ(sigma.hair_beta_m, .15F);
    EXPECT_FLOAT_EQ(sigma.hair_beta_n, .65F);
    EXPECT_FLOAT_EQ(sigma.hair_alpha_degrees, -5.F);
    EXPECT_FLOAT_EQ(sigma.index_of_refraction, 1.6F);
    for (auto index : {2U, 3U}) {
        auto const rgb = source.material_sources[index].surface->hair_absorption;
        // Float evaluation of PBRT's inverse reflectance fit at beta_n = 0.3.
        EXPECT_NEAR(rgb.x, .01385652F, 1.e-7F);
        EXPECT_EQ(rgb.y, 0.F);
        EXPECT_TRUE(std::isfinite(rgb.z) && rgb.z > 1.F);
    }
    auto const& defaults = *source.material_sources[4].surface;
    EXPECT_FLOAT_EQ(defaults.hair_absorption.z, 1.781F);
    EXPECT_FLOAT_EQ(defaults.hair_beta_m, .01F);
    EXPECT_FLOAT_EQ(defaults.hair_beta_n, 1.F);
    EXPECT_FALSE(source.material_sources[5].surface->hair);

    write(file, R"(WorldBegin
Texture "stripes" "float" "checkerboard"
Material "hair" "texture beta_n" "stripes"
Shape "sphere"
)");
    rejects([&] { static_cast<void>(assets::load_pbrt(file)); }, "spatial hair parameter 'beta_n'");
    for (auto const& bad :
         {std::pair{"\"float eta\" 0", "hair eta"}, std::pair{"\"float alpha\" 120", "hair cuticle tilt"},
          std::pair{"\"float eumelanin\" 3.4e38", "hair absorption"}, std::pair{"\"rgb sigma_a\" [1 -1 0]", "negative"}}) {
        write(file, std::string("WorldBegin\nMaterial \"hair\" ") + bad.first + "\nShape \"sphere\"\n");
        rejects([&] { static_cast<void>(assets::load_pbrt(file)); }, bad.second);
    }
}

void verify_scene(Path const& root) {
    write(root / "scene.pbrt", R"(Film "rgb" "integer xresolution" [800] "integer yresolution" [400]
LookAt 0 1 -5 0 1 0 0 1 0
Camera "perspective" "float fov" [60]
WorldBegin
MakeNamedMaterial "Wall" "string type" ["diffuse"] "rgb reflectance" [.6 .2 .1]
NamedMaterial "Wall"
Include "geometry/part.pbrt"
ObjectBegin "Lamp"
  Translate 0 2 0
  AreaLightSource "diffuse" "rgb L" [4 3 2]
  Shape "sphere" "float radius" [.25]
ObjectEnd
AttributeBegin
  Translate 3 0 0
  ObjectInstance "Lamp"
AttributeEnd
Translate -3 0 0
ObjectInstance "Lamp"
LightSource "point" "rgb I" [20 10 5] "point3 from" [0 3 0]
LightSource "infinite" "rgb L" [.2 .3 .4]
)");
    write(root / "geometry/part.pbrt", R"(Shape "plymesh" "string filename" ["models/quad.ply"]
AttributeBegin
  Material "coateddiffuse" "rgb reflectance" [.7 .7 .7] "float roughness" [.0625]
  Translate 0 0 2
  ReverseOrientation
  Shape "trianglemesh" "point3 P" [0 0 0 1 0 0 0 1 0]
AttributeEnd
)");
    write(
        root / "models/quad.ply",
        "ply\nformat ascii 1.0\nelement vertex 4\nproperty float x\nproperty float y\nproperty float z\nproperty float u\nproperty float v\nelement face 1\nproperty list uchar int vertex_indices\nend_header\n0 0 0 0 0\n1 0 0 1 0\n1 1 0 1 1\n0 1 0 0 1\n4 0 1 2 3\n");
    std::set<Path> observed;
    auto const     source = assets::load_pbrt(root / "scene.pbrt", [&](Path const& path, auto data) {
        require(!path.has_root_path() && !data.empty() && observed.insert(path).second,
                "PBRT observers need each relative dependency exactly once.");
    });
    require(source.format == assets::ModelFormat::Pbrt && source.mesh_sources.size() == 3 && source.instances.size() == 4,
            "PBRT must preserve one reusable mesh behind both object placements.");
    require(observed == std::set<Path>{"scene.pbrt", "geometry/part.pbrt", "models/quad.ply"},
            "Includes must resolve dependency paths relative to the initial scene.");
    require(source.cameras.size() == 1 && source.lights.size() == 1 && source.environments.size() == 1,
            "PBRT scene entities must survive staging.");
    require(source.cameras[0].aspect_ratio == 2.F && std::abs(source.cameras[0].vertical_fov_radians - 1.04719755F) < .0001F,
            "PBRT FOV applies to the shorter image axis.");
    require(std::abs(source.nodes[0].transform.m[3][2] + 5) < .0001F && std::abs(source.nodes[0].transform.m[3][1] - 1) < .0001F,
            "PBRT LookAt must become the inverse camera transform.");
    require(source.meshes[0]->indices.size() == 6 && source.meshes[0]->texcoord_mask == 1, "PLY polygons and UVs must import.");
    require(source.meshes[1]->vertices[0].normal.z < -.99F, "ReverseOrientation must flip normals and winding.");
    require(std::abs(source.material_sources[1].surface->coat_roughness - .5F) < .0001F,
            "PBRT and native GGX roughness widths must agree.");
    require(source.material_sources[2].surface->emission.x == 4 && !source.material_sources[2].surface->double_sided,
            "Area emitter radiance and sidedness must become native material properties.");
    auto const environment = platform::decode_radiance_hdr(source.environments[0].image->encoded);
    require(std::abs(environment.pixels[0] - .2F) < .004F && std::abs(environment.pixels[2] - .4F) < .004F,
            "Constant environment radiance must survive RGBE staging.");
    frames(source);
    write(root / "loop.pbrt", "WorldBegin\nInclude \"loop.pbrt\"\n");
    rejects([&] { static_cast<void>(assets::load_pbrt(root / "loop.pbrt")); }, "recursion");
    write(root / "bad.pbrt", "WorldBegin\nAttributeBegin\nObjectBegin \"bad\"\nAttributeEnd\n");
    rejects([&] { static_cast<void>(assets::load_pbrt(root / "bad.pbrt")); }, "mismatched");
    write(root / "bad.pbrt", "WorldBegin\nShape \"trianglemesh\" \"point3 P\" [0 0 0 1 0 0 0 1 0] \"integer indices\" [0 1 8]\n");
    rejects([&] { static_cast<void>(assets::load_pbrt(root / "bad.pbrt")); }, "index");
    write(root / "bad.pbrt", "WorldBegin\nMakeNamedMedium \"fog\" \"string type\" [\"uniformgrid\"]\n");
    rejects([&] { static_cast<void>(assets::load_pbrt(root / "bad.pbrt")); }, "spatial density-field");
    write(root / "missing.pbrt", R"(WorldBegin
Texture "missing" "spectrum" "imagemap" "string filename" "absent.tga"
Material "diffuse" "texture reflectance" "missing"
Shape "trianglemesh" "point3 P" [0 0 0 1 0 0 0 1 0]
)");
    bool typed = false;
    try {
        static_cast<void>(assets::load_pbrt(root / "missing.pbrt"));
    } catch (assets::MissingTextureDependency const&) {
        typed = true;
    }
    require(typed, "Missing PBRT textures need the existing explicit recovery workflow.");
    auto const recovered = assets::load_pbrt(root / "missing.pbrt", {}, false, {.allow_missing_textures = true});
    require(
        std::ranges::any_of(recovered.material_sources,
                            [](auto const& member) { return member.missing_bindings == std::vector<std::string>{"base_color_texture"}; }) &&
            std::ranges::find(recovered.missing_images, std::filesystem::path("absent.tga")) != recovered.missing_images.end(),
        "PBRT recovery must distinguish unavailable inputs from authored clears.");
    require(recovered.import_options.allow_missing_textures && !recovered.material_sources[0].surface->base_color_texture.image,
            "Missing-texture recovery must preserve the mesh without inventing an image.");
}
void camera_frames(Path const& root) {
    using namespace DirectX;
    struct Fixture {
        std::string_view        name;
        std::string_view        transform;
        XMFLOAT3                position;
        std::array<XMFLOAT3, 3> directions;
    };
    // Independent world-space rays from PBRT's inverse source transform and its
    // raster convention: image-right is +camera X, image-up is +camera Y.
    // https://pbr-book.org/4ed/Cameras_and_Film/Projective_Camera_Models
    // The last two transforms reproduce the reflected glass/teapot corpus cameras.
    std::array const fixtures{
        Fixture{"lookat", "LookAt 2 3 4 2 3 5 0 1 0", {2, 3, 4}, {{{0, 0, 1}, {.15572611F, 0, .98780027F}, {0, .08833115F, .99609116F}}}},
        Fixture{"glass",
                R"(Transform [ .999993 -.0000592354 .00373545 0
 7.27596e-12 .999874 .0158556 0
 .00373592 .0158555 -.999867 0
 -.0065528 -3.10084 25.6268 1 ])",
                {-.08935860F, 2.69412230F, 25.67259759F},
                {{{.003735450F, .015855615F, -.999867314F},
                  {.159414853F, .015662181F, -.987087433F},
                  {.003715617F, .104113684F, -.994558462F}}}},
        Fixture{"teapot",
                R"(Transform [ -.00561587 -.488405 -.872599 0
 0 .872613 -.488413 0
 -.999984 .00273835 .00489243 0
 -.0423531 -2.39555 27.8941 1 ])",
                {23.17012673F, 15.71421472F, -.17247628F},
                {{{-.872599069F, -.488412581F, .004900481F},
                  {-.862827762F, -.482454676F, -.150883199F},
                  {-.912329584F, -.409424570F, .005123606F}}}}};
    std::array<XMFLOAT2, 3> const samples{{{.5F, .5F}, {.75F, .5F}, {.5F, .25F}}};
    auto const                    directory = root / "CameraManaged";
    std::filesystem::remove_all(directory);
    auto const original = directory / "Original";
    auto const project_file = directory / "Project" / "Cameras.tproject";
    tajs::scene::create_native_project(project_file, "PBRT camera frames");
    tajs::scene::NativeProject project(project_file);
    auto                       database = project.asset_store().load_catalog();
    auto const                 baseline = database;
    struct Imported {
        assets::AssetId id;
        Path            snapshot;
    };
    std::vector<Imported> imported;
    for (auto const& fixture : fixtures) {
        auto const path = original / (std::string(fixture.name) + ".pbrt");
        write(path, std::string("Film \"rgb\" \"integer xresolution\" 1280 \"integer yresolution\" 720\n") +
                        std::string(fixture.transform) + "\nCamera \"perspective\" \"float fov\" 20.114292\nWorldBegin\n");
        auto const source = assets::load_pbrt(path);
        require(source.cameras.size() == 1 && source.nodes.size() == 1 && source.nodes[0].camera == 0,
                "A camera-only PBRT scene must preserve its source pose.");
        auto const pose = XMLoadFloat4x4(&source.nodes[0].transform);
        require(XMVector3NearEqual(pose.r[3], XMLoadFloat3(&fixture.position), XMVectorReplicate(.00005F)),
                "PBRT camera inversion must preserve its world-space origin.");
        auto const tangent = std::tan(source.cameras[0].vertical_fov_radians * .5F);
        for (std::size_t i = 0; i < samples.size(); ++i) {
            auto const uv = samples[i];
            auto const local = XMVectorSet((2 * uv.x - 1) * (16.F / 9.F) * tangent, (1 - 2 * uv.y) * tangent, 1, 0);
            auto const direction = XMVector3Normalize(XMVector3TransformNormal(local, pose));
            require(XMVector3NearEqual(direction, XMLoadFloat3(&fixture.directions[i]), XMVectorReplicate(.00002F)),
                    "PBRT source center/right/up rays must follow the authored camera basis, including reflection.");
        }
        auto const result =
            assets::apply_native_import(database, assets::read_native_import(path, assets::AssetKind::Scene, true),
                                        {.project_root = project_file.parent_path(), .mode = assets::ImportSourceMode::ProjectSource});
        imported.push_back({result.asset, database.find(result.asset)->source});
    }
    auto const verify = [&] {
        for (std::size_t i = 0; i < fixtures.size(); ++i) {
            auto const* record = database.find(imported[i].id);
            auto const* imported_scene = record ? record->get<assets::SceneAsset>() : nullptr;
            require(imported_scene, "Each PBRT camera needs its managed native Scene.");
            auto level = imported_scene->graph;
            for (std::size_t entity = 0; entity < level.size(); ++entity) {
                auto const value = level.record_at(entity);
                if (value.components.camera) {
                    require(level.active_camera == 0, "Each camera fixture must resolve exactly one authored camera.");
                    level.active_camera = value.id;
                }
            }
            require(level.active_camera != 0, "The imported camera must be selectable in the authored Scene.");
            assets::AssetDatabase authored;
            auto const            camera_scene = authored.create("Camera frame", assets::SceneAsset{level});
            auto const            decoded = assets::decode_native_asset(assets::encode_native_asset(*authored.find(camera_scene), {}), {});
            auto const&           restored = decoded.get<assets::SceneAsset>()->graph;
            for (auto const* document : std::array<tajs::scene::SceneDocument const*, 2>{&level, &restored}) {
                auto const camera = tajs::scene::evaluate_scene_camera(*document);
                require(XMVector3NearEqual(XMLoadFloat3(&camera.position), XMLoadFloat3(&fixtures[i].position), XMVectorReplicate(.00005F)),
                        "Native camera evaluation must retain the PBRT source origin after save/reopen.");
                auto const projection = camera.view() * camera.projection(16.F / 9.F);
                auto       centered_view = camera.view();
                centered_view.r[3] = XMVectorSet(0, 0, 0, 1);
                auto const inverse = XMMatrixInverse(nullptr, centered_view * camera.projection(16.F / 9.F));
                auto const origin = XMLoadFloat3(&camera.position);
                for (std::size_t sample = 0; sample < samples.size(); ++sample) {
                    auto const uv = samples[sample];
                    auto const expected = XMLoadFloat3(&fixtures[i].directions[sample]);
                    auto const ndc = XMVectorSet(2 * uv.x - 1, 1 - 2 * uv.y, .5F, 1);
                    auto const point = XMVector3TransformCoord(ndc, inverse);
                    auto const ray = XMVector3Normalize(point);
                    require(XMVector3NearEqual(ray, expected, XMVectorReplicate(.00005F)),
                            "Native primary rays must retain PBRT center/right/up directions, including a reflected camera frame.");
                    auto const projected = XMVector3TransformCoord(origin + expected * 10, projection);
                    require(std::abs(XMVectorGetX(projected) - XMVectorGetX(ndc)) < .00005F &&
                                std::abs(XMVectorGetY(projected) - XMVectorGetY(ndc)) < .00005F,
                            "Native raster projection and primary-ray reconstruction must agree with PBRT film coordinates.");
                }
            }
        }
    };
    verify();
    auto revisions = tajs::scene::project_asset_revisions(project);
    tajs::scene::write_project_changes(project, baseline, database, revisions);
    std::filesystem::rename(original, directory / "OriginalOffline");
    tajs::scene::NativeProject reopened(project_file);
    database = reopened.asset_store().load_catalog();
    verify();
    for (auto const& value : imported) {
        auto const result =
            assets::apply_native_import(database,
                                        assets::read_project_import(database, value.snapshot, assets::AssetKind::Scene,
                                                                    {.existing = value.id, .replay_snapshot = true}),
                                        {.project_root = project_file.parent_path(), .existing = value.id, .allow_index_matches = true});
        require(result.asset == value.id && !result.replace_hierarchy,
                "Unchanged managed camera reimport must retain the native identity and reflected transform.");
    }
    verify();
}
void textures(Path const& root) {
    // Same encoded bytes, two explicitly different native interpretations.
    std::string tga(18, '\0');
    tga[2] = 2;
    tga[12] = 1;
    tga[14] = 1;
    tga[16] = 24;
    tga[17] = 32;
    tga.append(3, static_cast<char>(128));
    write(root / "mid.tga", tga);
    auto const png = platform::encode_texture_png({1, 1, {128, 128, 128, 255}});
    write(root / "mid.PNG", {reinterpret_cast<char const*>(png.data()), png.size()});
    write(root / "textures.pbrt", R"(WorldBegin
Texture "tga-linear" "spectrum" "imagemap" "string filename" "mid.tga"
Texture "tga-srgb" "spectrum" "imagemap" "string filename" "mid.tga" "string encoding" "sRGB"
Texture "png-srgb" "spectrum" "imagemap" "string filename" "mid.PNG"
Texture "png-linear" "spectrum" "imagemap" "string filename" "mid.PNG" "string encoding" "linear"
Texture "float-png-srgb" "float" "imagemap" "string filename" "mid.PNG"
Texture "checker" "spectrum" "checkerboard"
Material "diffuse" "texture reflectance" "tga-linear"
Shape "sphere"
Material "diffuse" "texture reflectance" "tga-srgb"
Shape "sphere"
Material "diffuse" "texture reflectance" "png-srgb"
Shape "sphere"
Material "diffuse" "texture reflectance" "png-linear"
Shape "sphere"
)");
    auto const source = assets::load_pbrt(root / "textures.pbrt");
    require(source.images.size() == 5 && source.material_sources.size() == 4,
            "Image identity must include its decoding transfer function without duplicating identical uses.");
    for (std::size_t i = 0; i < source.material_sources.size(); ++i) {
        auto const expected = i == 0 || i == 3 ? assets::TextureColorSpace::Linear : assets::TextureColorSpace::SRgb;
        require(source.images[i].color_space == expected &&
                    source.material_sources[i].surface->base_color_texture.color_space == expected &&
                    source.images[i].image == source.material_sources[i].surface->base_color_texture.image,
                "PBRT image encoding must survive both the source binding and native texture asset metadata.");
    }
    require(source.images[0].image != source.images[1].image && source.images[2].image != source.images[3].image &&
                source.images[0].key != source.images[1].key && source.images[2].key != source.images[3].key,
            "A shared file imported as linear and sRGB must produce independent stable native texture identities.");
    require(source.images.back().color_space == assets::TextureColorSpace::SRgb,
            "Generated checkerboards encode linear reflectance to sRGB exactly once.");
    write(root / "bad-encoding.pbrt", R"(WorldBegin
Texture "bad" "spectrum" "imagemap" "string filename" "mid.tga" "string encoding" "gamma 2.2"
)");
    rejects([&] { static_cast<void>(assets::load_pbrt(root / "bad-encoding.pbrt")); }, "encoding");
}
void save_png(Path const& path, std::vector<std::uint8_t> rgba) {
    auto const encoded = platform::encode_texture_png({1, 1, std::move(rgba)});
    write(path, {reinterpret_cast<char const*>(encoded.data()), encoded.size()});
}

void material_maps(Path const& root) {
    save_png(root / "red.png", {255, 0, 0, 255});
    save_png(root / "alpha.png", {255, 0, 0, 128});
    write(root / "material-maps.pbrt", R"(WorldBegin
Texture "channel" "float" "imagemap" "string filename" "red.png" "float uscale" 2 "float vscale" 3 "float udelta" .25 "float vdelta" .125
Texture "channel" "spectrum" "imagemap" "string filename" "red.png" "float uscale" 2 "float vscale" 3 "float udelta" .25 "float vdelta" .125
Texture "alpha" "float" "imagemap" "string filename" "alpha.png" "float scale" 2 "bool invert" true "float uscale" 2 "float vscale" 3 "float udelta" .25 "float vdelta" .125
Texture "product" "float" "scale" "texture tex" "channel" "texture scale" "alpha"
Texture "mix" "spectrum" "mix" "texture tex1" "channel" "rgb tex2" [0 0 1] "texture amount" "product"
Material "conductor" "texture reflectance" "channel" "texture roughness" "channel"
Shape "sphere"
Material "coateddiffuse" "texture roughness" "alpha" "bool remaproughness" false
Shape "sphere"
Material "diffuse" "texture reflectance" "mix"
Shape "sphere"
)");
    auto const  source = assets::load_pbrt(root / "material-maps.pbrt");
    auto const& metal = *source.material_sources.at(0).surface;
    require(metal.metallic == 1 && metal.roughness == 1 && metal.metallic_roughness_texture.image,
            "Mapped conductor roughness needs the native packed map with unit scalar factors.");
    auto const packed = platform::decode_texture_image(metal.metallic_roughness_texture.image->encoded);
    require(packed.pixels[0] == 255 && packed.pixels[2] == 255 &&
                std::abs(float(packed.pixels[1]) / 255.F - std::pow(1.F / 3.F, .25F)) < .004F,
            "PBRT float RGB average must be converted to native GGX roughness in G while B preserves full metalness.");
    auto const& transform = metal.metallic_roughness_texture.transform;
    require(transform.scale == std::array{2.F, 3.F} && transform.offset == std::array{.25F, -2.125F},
            "Roughness baking must preserve source tiling and the native flipped-V offset.");
    float const alpha = std::pow((128.F / 255.F + .055F) / 1.055F, 2.4F);
    float const inverted = 1 - 2 * alpha;
    auto const& coat = *source.material_sources.at(1).surface;
    auto const  coat_map = platform::decode_texture_image(coat.coat_roughness_texture.image->encoded);
    require(coat.coat_roughness == 1 && std::abs(float(coat_map.pixels[1]) / 255.F - std::sqrt(inverted)) < .006F,
            "Nonopaque float maps select encoded alpha, then scale and invert before roughness conversion.");
    auto const& mixed = *source.material_sources.at(2).surface;
    auto const  mixed_map = platform::decode_texture_image(mixed.base_color_texture.image->encoded);
    require(mixed.base_color_texture.color_space == assets::TextureColorSpace::Linear &&
                std::abs(float(mixed_map.pixels[0]) / 255.F - (1 - inverted / 3.F)) < .008F && mixed_map.pixels[1] == 0 &&
                std::abs(float(mixed_map.pixels[2]) / 255.F - inverted / 3.F) < .008F,
            "Nested scale and mix must evaluate float maps and RGB branches in linear space.");
    require(std::ranges::any_of(source.diagnostics, [](auto const& message) { return message.find("8-bit") != std::string::npos; }),
            "Derived-map quantization must be visible in native import diagnostics.");
    write(root / "incompatible-maps.pbrt", R"(WorldBegin
Texture "a" "float" "imagemap" "string filename" "red.png"
Texture "b" "float" "imagemap" "string filename" "red.png" "float uscale" 2
Texture "bad" "float" "scale" "texture tex" "a" "texture scale" "b"
)");
    rejects([&] { static_cast<void>(assets::load_pbrt(root / "incompatible-maps.pbrt")); }, "common map");
}
void diffuse_transmission(Path const& root) {
    save_png(root / "red.png", {255, 0, 0, 255});
    write(root / "diffuse-transmission.pbrt", R"(WorldBegin
Material "diffusetransmission"
Shape "sphere"
Material "diffusetransmission" "rgb reflectance" [.1 .2 .3] "rgb transmittance" [.4 .2 .1]
Shape "sphere"
Material "diffusetransmission" "rgb reflectance" [0 0 0] "rgb transmittance" [.2 .4 .1]
Shape "sphere"
Material "diffusetransmission" "rgb reflectance" [.2 .1 .3] "rgb transmittance" [0 0 0]
Shape "sphere"
Texture "color" "spectrum" "imagemap" "string filename" "red.png"
Material "diffusetransmission" "texture reflectance" "color" "rgb transmittance" [.3 .2 .1] "float scale" .5
Shape "sphere"
)");
    auto const                             source = assets::load_pbrt(root / "diffuse-transmission.pbrt");
    std::array<DirectX::XMFLOAT3, 5> const expected_r{{{.25F, .25F, .25F}, {.1F, .2F, .3F}, {}, {.2F, .1F, .3F}, {.5F, 0, 0}}};
    std::array<DirectX::XMFLOAT3, 5> const expected_t{{{.25F, .25F, .25F}, {.4F, .2F, .1F}, {.2F, .4F, .1F}, {}, {.15F, .1F, .05F}}};
    for (std::size_t i = 0; i < expected_r.size(); ++i) {
        auto const& material = *source.material_sources[i].surface;
        auto const  effective = [](DirectX::XMFLOAT3 color, assets::TextureBinding const& binding, float weight) {
            std::array value{color.x * weight, color.y * weight, color.z * weight};
            if (binding.image) {
                auto const image = platform::decode_texture_unorm(binding.image->encoded);
                for (unsigned c = 0; c < 3; ++c)
                    value[c] *= image.pixels[c];
            }
            return value;
        };
        auto const reflected = effective(material.base_color, material.base_color_texture, 1 - material.diffuse_transmission);
        auto const transmitted =
            effective(material.diffuse_transmission_color, material.diffuse_transmission_color_texture, material.diffuse_transmission);
        std::array const r{expected_r[i].x, expected_r[i].y, expected_r[i].z};
        std::array const t{expected_t[i].x, expected_t[i].y, expected_t[i].z};
        for (unsigned c = 0; c < 3; ++c)
            require(std::abs(reflected[c] - r[c]) < .003F && std::abs(transmitted[c] - t[c]) < .003F,
                    "PBRT diffuse transmission must preserve both effective reflected and transmitted RGB lobes.");
    }
    write(root / "diffuse-transmission-limit.pbrt", R"(WorldBegin
Material "diffusetransmission" "rgb reflectance" [.8 0 0] "rgb transmittance" [0 .8 0]
Shape "sphere"
)");
    rejects([&] { static_cast<void>(assets::load_pbrt(root / "diffuse-transmission-limit.pbrt")); }, "native lobe representation");
}

void mesh_recovery(Path const& root) {
    write(root / "mesh-recovery.pbrt", R"(WorldBegin
Shape "trianglemesh" "point3 P" [0 0 0 2 0 0 0 2 0 1 1 1]
    "normal N" [0 0 0 0 0 2 0 0 2 0 0 0] "integer indices" [0 1 2 3 3 3]
ReverseOrientation
Shape "trianglemesh" "point3 P" [0 0 0 2 0 0 0 2 0 1 1 1]
    "normal N" [0 0 0 0 0 2 0 0 2 0 0 0] "integer indices" [0 1 2 3 3 3]
)");
    auto const source = assets::load_pbrt(root / "mesh-recovery.pbrt");
    frames(source);
    require(source.meshes.size() == 2 && source.meshes[0]->indices.size() == 6 && source.meshes[1]->indices.size() == 6 &&
                source.meshes[0]->vertices[0].normal.z > .99F && source.meshes[1]->vertices[0].normal.z < -.99F,
            "Zero authored normals and collapsed faces need finite shading frames without changing ordinary-face coverage or orientation.");
    require(std::ranges::any_of(source.diagnostics, [](auto const& message) { return message.find("zero-length") != std::string::npos; }),
            "Repairing unusable authored normals must be visible in import diagnostics.");
    write(root / "shape-displacement.pbrt", R"(WorldBegin
Shape "plymesh" "string filename" "models/quad.ply" "texture displacement" "height" "float edgelength" .1
)");
    rejects([&] { static_cast<void>(assets::load_pbrt(root / "shape-displacement.pbrt")); }, "adaptive tessellation");
}

void bump_maps(Path const& root) {
    save_png(root / "red.png", {255, 0, 0, 255});
    core::LinearImage heights{
        2U, 2U, {-2.F, -2.F, -2.F, 1.F, .125F, .125F, .125F, 1.F, 3.F, 3.F, 3.F, 1.F, -.000125F, -.000125F, -.000125F, 1.F}};
    auto const encoded = platform::encode_pfm(heights);
    write(root / "heights.pfm", {reinterpret_cast<char const*>(encoded.data()), encoded.size()});
    write(root / "bump.pbrt", R"(WorldBegin
Texture "height" "float" "imagemap" "string filename" "heights.pfm" "float scale" -.5
    "float uscale" 2 "float vscale" 3 "float udelta" .25 "float vdelta" .125 "string wrap" "clamp"
Material "diffuse" "texture displacement" "height"
Shape "sphere"
Material "diffuse" "float displacement" -.002
Shape "sphere"
)");
    std::set<Path> observed;
    auto const     source = assets::load_pbrt(root / "bump.pbrt", [&](Path const& path, auto) { observed.insert(path); });
    require(observed == std::set<Path>{"bump.pbrt", "heights.pfm"}, "Managed bump imports must retain their original height dependency.");
    auto const& material = *source.material_sources[0].surface;
    require(material.bump_texture.image && material.bump_texture.color_space == assets::TextureColorSpace::Linear &&
                material.bump_texture.address_u == assets::TextureAddress::Clamp &&
                material.bump_texture.address_v == assets::TextureAddress::Clamp &&
                material.bump_texture.transform.scale == std::array{2.F, 3.F} &&
                material.bump_texture.transform.offset == std::array{.25F, -2.125F},
            "Bump import must preserve its linear interpretation, wrap mode and full flipped-V mapping.");
    auto const restored = platform::decode_pfm(material.bump_texture.image->encoded, false);
    require(restored.width == 2 && restored.height == 2, "Float bump import must preserve native image resolution.");
    for (std::size_t i = 0; i < heights.pixels.size(); i += 4)
        require(restored.pixels[i] * material.bump_scale == -.5F * heights.pixels[i],
                "Bump heights must retain signed metres and sub-8-bit detail without clamping or unit-UV normal baking.");
    auto const& constant = *source.material_sources[1].surface;
    auto const  constant_image = platform::decode_pfm(constant.bump_texture.image->encoded, false);
    require(constant_image.pixels[0] * constant.bump_scale == -.002F,
            "A constant signed height must reach the native curvature-aware bump evaluator.");
    write(root / "conflicting-bump.pbrt", R"(WorldBegin
Material "diffuse" "string normalmap" "red.png" "float displacement" .1
Shape "sphere"
)");
    rejects([&] { static_cast<void>(assets::load_pbrt(root / "conflicting-bump.pbrt")); }, "either a normal map");
}

void alpha_maps(Path const& root) {
    auto const directory = root / "alpha-contract";
    std::filesystem::remove_all(directory);
    auto const original = directory / "Original";
    auto const color = platform::encode_texture_png({2U, 1U, {64, 128, 255, 0, 255, 64, 128, 50}});
    auto const coverage = platform::encode_texture_png({2U, 1U, {0, 0, 0, 255, 255, 255, 255, 255}});
    write(original / "color.png", {reinterpret_cast<char const*>(color.data()), color.size()});
    write(original / "mask.png", {reinterpret_cast<char const*>(coverage.data()), coverage.size()});
    write(original / "alpha.pbrt", R"(WorldBegin
Texture "paint" "spectrum" "imagemap" "string filename" "color.png" "string encoding" "linear"
    "float uscale" 2 "float vscale" 3 "float udelta" .25 "float vdelta" .125 "string wrap" "clamp"
Texture "mask" "float" "imagemap" "string filename" "mask.png" "string encoding" "linear" "float scale" .5
    "float uscale" 2 "float vscale" 3 "float udelta" .25 "float vdelta" .125 "string wrap" "clamp"
MakeNamedMaterial "Paint" "string type" "diffuse" "texture reflectance" "paint"
NamedMaterial "Paint"
Shape "sphere" "texture alpha" "mask"
Shape "sphere" "float alpha" .25
Shape "sphere"
Material "diffuse" "rgb reflectance" [.2 .4 .6]
Shape "sphere" "texture alpha" "mask"
)");
    std::set<Path> observed;
    auto const     source = assets::load_pbrt(original / "alpha.pbrt", [&](Path const& path, auto) { observed.insert(path); });
    require(observed == std::set<Path>{"alpha.pbrt", "color.png", "mask.png"},
            "Managed alpha packing must retain both original color and coverage dependencies.");
    require(source.material_sources.size() == 4 && source.material_sources[0].key != source.material_sources[1].key &&
                source.material_sources[0].key != source.material_sources[2].key &&
                source.material_sources[1].key != source.material_sources[2].key,
            "Different shape alpha scopes must not collide with their shared named material during native import.");
    for (std::size_t i : {0U, 1U, 3U}) {
        auto const& material = *source.material_sources[i].surface;
        auto const  packed = platform::decode_texture_image(material.base_color_texture.image->encoded);
        require(material.alpha_blend && material.opacity == 1 && packed.width == 2 && packed.height == 1 &&
                    packed.pixels[3] == (i == 1 ? 64 : 0) && packed.pixels[7] == (i == 1 ? 64 : 128),
                "PBRT shape coverage must remain independent of the reflectance image's unrelated alpha channel.");
        require(material.base_color_texture.color_space == assets::TextureColorSpace::Linear &&
                    material.base_color_texture.transform.scale == std::array{2.F, 3.F} &&
                    material.base_color_texture.transform.offset == std::array{.25F, -2.125F} &&
                    material.base_color_texture.address_u == assets::TextureAddress::Clamp &&
                    material.base_color_texture.address_v == assets::TextureAddress::Clamp,
                "Native RGBA coverage packing must preserve the exact common UV mapping and wrap mode.");
        require(i == 3 ? (packed.pixels[0] == 51 && packed.pixels[1] == 102 && packed.pixels[2] == 153)
                       : (packed.pixels[0] == 64 && packed.pixels[1] == 128 && packed.pixels[2] == 255 && packed.pixels[4] == 255 &&
                          packed.pixels[5] == 64 && packed.pixels[6] == 128),
                "Packing coverage must preserve both textured and constant reflectance values.");
    }
    require(!source.material_sources[2].surface->alpha_blend,
            "A shape without authored alpha must remain opaque even if its reflectance image has an alpha channel.");
    auto const project_file = directory / "Project" / "Alpha.tproject";
    tajs::scene::create_native_project(project_file, "PBRT shape coverage");
    tajs::scene::NativeProject project(project_file);
    auto                       database = project.asset_store().load_catalog();
    auto const                 baseline = database;
    auto const                 imported =
        assets::apply_native_import(database, assets::read_native_import(original / "alpha.pbrt", assets::AssetKind::Scene, true),
                                    {.project_root = project_file.parent_path(), .mode = assets::ImportSourceMode::ProjectSource});
    auto const                   snapshot = database.find(imported.asset)->source;
    std::vector<assets::AssetId> ids;
    for (auto const& material : source.material_sources) {
        auto const* record = database.find(snapshot, "material:" + material.key);
        require(record, "Every shape coverage scope needs a native material identity.");
        ids.push_back(record->id);
    }
    auto revisions = tajs::scene::project_asset_revisions(project);
    tajs::scene::write_project_changes(project, baseline, database, revisions);
    std::filesystem::rename(original, directory / "OriginalOffline");
    tajs::scene::NativeProject reopened(project_file);
    database = reopened.asset_store().load_catalog();
    auto const check_native = [&] {
        for (std::size_t i = 0; i < ids.size(); ++i) {
            auto const  material = database.resolve_material(ids[i]);
            auto const& expected = *source.material_sources[i].surface;
            auto const* record = database.find(snapshot, "material:" + source.material_sources[i].key);
            require(record && record->id == ids[i] && material.base_color_texture.image &&
                        material.base_color_texture.image->encoded == expected.base_color_texture.image->encoded &&
                        material.base_color_texture.transform == expected.base_color_texture.transform &&
                        material.alpha_blend == expected.alpha_blend && material.opacity == expected.opacity,
                    "Offline native reopening and managed reimport must preserve shape-specific coverage images, mappings and identities.");
        }
    };
    check_native();
    auto const reimported = assets::apply_native_import(
        database,
        assets::read_project_import(database, snapshot, assets::AssetKind::Scene, {.existing = imported.asset, .replay_snapshot = true}),
        {.project_root = project_file.parent_path(), .existing = imported.asset, .allow_index_matches = true});
    require(reimported.asset == imported.asset && !reimported.replace_hierarchy,
            "An unchanged managed alpha import must preserve its native composition identity and hierarchy.");
    check_native();
    write(directory / "incompatible-alpha.pbrt", R"(WorldBegin
Texture "paint" "spectrum" "imagemap" "string filename" "OriginalOffline/color.png"
Texture "mask" "float" "imagemap" "string filename" "OriginalOffline/mask.png" "float uscale" 2
Material "diffuse" "texture reflectance" "paint"
Shape "sphere" "texture alpha" "mask"
)");
    rejects([&] { static_cast<void>(assets::load_pbrt(directory / "incompatible-alpha.pbrt")); }, "common map");
}
TEST(AssetsPbrtImport, CurveChordDiagnostic) {
    tajs::test::TestDirectory temp;
    auto const                file = Path(temp.path()) / "bend.pbrt";
    write(file, R"(WorldBegin
Shape "curve" "string type" "cylinder" "point3 P" [0 0 0 1 0 0 2 0 0 3 0 0] "float width" .01
Shape "curve" "string type" "cylinder" "point3 P" [0 0 0 1 .125 0 2 .125 0 3 0 0] "float width" .015625
WorldEnd
)");
    auto const source = assets::load_pbrt(file);
    // The source midpoint is six diameters off the chord. The convex hull
    // gives a conservative eight-diameter bound. The straight span adds zero.
    EXPECT_TRUE(std::ranges::any_of(source.diagnostics, [](auto const& message) {
        return message.contains("1 curve span(s) with a centerline") && message.contains("largest bound was 8.");
    }));
}

void curves(Path const& directory) {
    auto const original = directory / "Original";
    write(original / "curves.pbrt", R"(WorldBegin
MakeNamedMaterial "Fiber" "string type" "hair" "float eumelanin" .6
NamedMaterial "Fiber"
ObjectBegin "Tuft"
Include "geometry/strands.pbrt"
ObjectEnd
ObjectInstance "Tuft"
Translate 2 0 0
ObjectInstance "Tuft"
)");
    write(original / "geometry/strands.pbrt",
          R"(Shape "curve" "string type" "cylinder" "point P" [0 0 0 0 .5 0 0 1.5 0 0 2 0] "float width0" .5 "float width1" .25
Shape "curve" "string type" "cylinder" "string basis" "bspline" "point3 P" [2 0 0 2 1 0 2 2 0 2 3 0 2 4 0] "float width" .4
ReverseOrientation
Shape "curve" "string type" "cylinder" "integer degree" 2 "point3 P" [3 0 0 4 1 0 3 2 0] "float width0" .12 "float width1" 0
)");
    auto const source = assets::load_pbrt(original / "curves.pbrt");
    require(source.meshes.size() == 2 && source.mesh_sources.size() == 2 && source.instances.size() == 4 &&
                source.instances[0].mesh == source.instances[2].mesh && source.instances[1].mesh == source.instances[3].mesh &&
                source.instances[0].transform.m[3][0] == 0 && source.instances[2].transform.m[3][0] == 2,
            "Consecutive curves must batch together, preserve orientation boundaries and share geometry between object instances.");
    require(source.mesh_sources[0].key != source.mesh_sources[1].key &&
                source.mesh_sources[0].key.starts_with("geometry/strands.pbrt:curve:index:") &&
                source.material_sources[0].key == source.material_sources[1].key && source.material_sources[0].name == "Fiber",
            "Curve identity must retain the authored range and the shared fiber material.");
    auto const& straight = *source.meshes[0];
    auto const  near = [](float a, float b) { return std::abs(a - b) < 1e-5F; };
    require(straight.vertices.size() == 45 && straight.indices.size() == 144 && straight.texcoord_mask == 1,
            "Each straight span must contribute a tube with a UV seam and shared rings between B-spline spans.");
    require(near(straight.vertices[0].position.z, .25F) && near(straight.vertices[9].position.z, .125F) && straight.vertices[0].uv.x == 0 &&
                straight.vertices[9].uv.x == 1 && straight.vertices[8].uv.y == 0 && straight.vertices[0].uv.y == 1,
            "PBRT endpoint diameters must taper the tube and native tangents must use longitudinal U.");
    require(near(straight.vertices[18].position.y, 1) && near(straight.vertices[27].position.y, 2) &&
                near(straight.vertices[36].position.y, 3) && straight.vertices[27].uv.x == .5F,
            "Uniform cubic B-splines must evaluate at their native endpoint and interior knot positions.");
    for (auto const& vertex : straight.vertices) {
        require(near(vertex.tangent.y, 1) && vertex.tangent.w == 1, "A straight fiber must keep its exact longitudinal shading axis.");
    }
    auto const& bent = *source.meshes[1];
    require(std::ranges::any_of(bent.vertices, [&](auto const& vertex) { return near(vertex.uv.x, .5F) && vertex.position.x > 3.49F; }) &&
                std::ranges::any_of(bent.vertices,
                                    [](auto const& vertex) {
                                        return vertex.uv.x == 1 && vertex.position.x == 3 && vertex.position.y == 2 &&
                                               vertex.position.z == 0;
                                    }) &&
                bent.vertices.front().tangent.w == -1,
            "Quadratic centerline curvature, zero-width tips and reversed shading frames must survive tessellation.");
    for (auto const& mesh : source.meshes) {
        for (std::size_t triangle = 0; triangle < mesh->indices.size(); triangle += 3) {
            auto const &a = mesh->vertices[mesh->indices[triangle]], &b = mesh->vertices[mesh->indices[triangle + 1]],
                       &c = mesh->vertices[mesh->indices[triangle + 2]];
            auto const edge1 = DirectX::XMVectorSubtract(DirectX::XMLoadFloat3(&b.position), DirectX::XMLoadFloat3(&a.position));
            auto const edge2 = DirectX::XMVectorSubtract(DirectX::XMLoadFloat3(&c.position), DirectX::XMLoadFloat3(&a.position));
            auto const normal = DirectX::XMLoadFloat3(&a.normal);
            require(DirectX::XMVectorGetX(DirectX::XMVector3Dot(DirectX::XMVector3Cross(edge1, edge2), normal)) > 0,
                    "Curve triangle winding must follow the radial normal and flip with ReverseOrientation.");
        }
    }
    frames(source);

    auto const project_file = directory / "Project" / "Curves.tproject";
    scene::create_native_project(project_file, "PBRT curves");
    scene::NativeProject project(project_file);
    auto                 database = project.asset_store().load_catalog();
    auto const           baseline = database;
    auto const           imported =
        assets::apply_native_import(database, assets::read_native_import(original / "curves.pbrt", assets::AssetKind::Scene, true),
                                    {.project_root = project_file.parent_path(), .mode = assets::ImportSourceMode::ProjectSource});
    auto const  snapshot = database.find(imported.asset)->source;
    auto const* fiber = database.find(snapshot, "material:" + source.material_sources.front().key);
    ASSERT_NE(fiber, nullptr);
    auto const fiber_id = fiber->id;
    ASSERT_TRUE(database.set_material_parameter(fiber_id, "hair_beta_n", "0.68"));
    std::vector<assets::AssetId> meshes;
    for (auto const& mesh : source.mesh_sources) {
        auto const* record = database.find(snapshot, "mesh:" + mesh.key);
        require(record, "Each curve batch must have a durable native mesh identity.");
        meshes.push_back(record->id);
    }
    auto revisions = scene::project_asset_revisions(project);
    scene::write_project_changes(project, baseline, database, revisions);
    std::filesystem::rename(original, directory / "OriginalOffline");
    scene::NativeProject reopened(project_file);
    database = reopened.asset_store().load_catalog();
    auto const check_native = [&] {
        auto const material = database.resolve_material(fiber_id);
        EXPECT_TRUE(material.hair);
        EXPECT_FLOAT_EQ(material.hair_absorption.z, .822F);
        EXPECT_FLOAT_EQ(material.hair_beta_n, .68F);
        for (std::size_t i = 0; i < meshes.size(); ++i) {
            auto const* record = database.find(snapshot, "mesh:" + source.mesh_sources[i].key);
            require(record && record->id == meshes[i], "Reopening and reimport must preserve curve batch identities.");
            auto const  payload = record->payload_data();
            auto const& asset = std::get<assets::StaticMeshAsset>(*payload);
            ASSERT_EQ(asset.slots.size(), 1U);
            EXPECT_EQ(asset.slots.front().material, fiber_id);
            auto const& mesh = *asset.primitives[0].mesh;
            auto const& expected = *source.meshes[i];
            require(mesh.indices == expected.indices &&
                        std::ranges::equal(std::as_bytes(std::span(mesh.vertices)), std::as_bytes(std::span(expected.vertices))),
                    "The native bulk and managed reimport must reproduce the curve triangles and shading frames bit for bit.");
        }
    };
    check_native();
    auto const reimported = assets::apply_native_import(
        database,
        assets::read_project_import(database, snapshot, assets::AssetKind::Scene, {.existing = imported.asset, .replay_snapshot = true}),
        {.project_root = project_file.parent_path(), .existing = imported.asset, .allow_index_matches = true});
    require(reimported.asset == imported.asset && !reimported.replace_hierarchy,
            "The unchanged managed curve source must preserve its native scene hierarchy and identity.");
    check_native();

    std::string const strand =
        "Shape \"curve\" \"string type\" \"cylinder\" \"point3 P\" [0 0 0 0 .5 0 0 1.5 0 0 2 0] \"float width\" .5\n";
    std::string many = "WorldBegin\n";
    for (unsigned i = 0; i < 2049; ++i) {
        many += strand;
    }
    write(directory / "many.pbrt", many);
    auto const batched = assets::load_pbrt(directory / "many.pbrt");
    require(batched.meshes.size() == 2 && batched.meshes[0]->indices.size() + batched.meshes[1]->indices.size() == 2049U * 48U &&
                batched.mesh_sources[0].key != batched.mesh_sources[1].key,
            "Crossing the curve batch limit must retain every strand and assign a distinct source range.");
    write(directory / "bad.pbrt", "WorldBegin\nShape \"curve\" \"string type\" \"ribbon\"\n");
    rejects([&] { static_cast<void>(assets::load_pbrt(directory / "bad.pbrt")); }, "curve type 'ribbon'");
    write(directory / "bad.pbrt", "WorldBegin\nShape \"curve\" \"string type\" \"cylinder\" \"point3 P\" [0 0 0]\n");
    rejects([&] { static_cast<void>(assets::load_pbrt(directory / "bad.pbrt")); }, "control points");
}

void ply() {
    for (bool big : {false, true}) {
        std::string storage =
            std::string("ply\nformat ") + (big ? "binary_big_endian" : "binary_little_endian") +
            " 1.0\nelement vertex 3\nproperty float x\nproperty float y\nproperty float z\nelement face 1\nproperty list uchar int vertex_indices\nend_header\n";
        auto const append = [&](auto value) {
            auto data = std::bit_cast<std::array<char, sizeof(value)>>(value);
            if (big != (std::endian::native == std::endian::big))
                std::ranges::reverse(data);
            storage.append(data.data(), data.size());
        };
        for (float f : {0.F, 0.F, 0.F, 1.F, 0.F, 0.F, 0.F, 1.F, 0.F})
            append(f);
        append(std::uint8_t{3});
        for (std::int32_t i = 0; i < 3; ++i)
            append(i);
        auto const mesh = assets::decode_ply(bytes(storage));
        require(mesh.vertices.size() == 3 && mesh.indices == std::vector<std::uint32_t>{0, 1, 2},
                "Both binary PLY byte orders must decode.");
        storage.pop_back();
        rejects([&] { static_cast<void>(assets::decode_ply(bytes(storage))); }, "truncated");
    }
    auto const concave = assets::decode_ply(bytes(
        "ply\nformat ascii 1.0\nelement vertex 5\nproperty float x\nproperty float y\nproperty float z\nelement face 1\nproperty list uchar int vertex_indices\nend_header\n0 0 0\n2 0 0\n2 2 0\n1 1 0\n0 2 0\n5 0 1 2 3 4\n"));
    require(concave.indices.size() == 9, "Concave polygons need ear clipping, not a triangle fan.");
}
void pfm() {
    for (bool big : {false, true}) {
        std::string storage = std::string("PF\n2 1\n") + (big ? "2\n" : "-2\n");
        for (float value : {1.F, 2.F, 3.F, .5F, .25F, .125F}) {
            auto data = std::bit_cast<std::array<char, 4>>(value);
            if (big != (std::endian::native == std::endian::big))
                std::ranges::reverse(data);
            storage.append(data.data(), data.size());
        }
        auto const image = platform::decode_pfm(bytes(storage));
        require(image.width == 2 && image.height == 1 && image.pixels[0] == 2 && image.pixels[2] == 6 && image.pixels[6] == .25F,
                "PFM scaling and byte order must preserve radiance.");
        auto const roundtrip = platform::decode_radiance_hdr(platform::encode_radiance_hdr(image));
        require(roundtrip.width == 2 && std::abs(roundtrip.pixels[2] - 6) < .04F, "HDR encoding must support short legacy scanlines.");
        storage.pop_back();
        rejects([&] { static_cast<void>(platform::decode_pfm(bytes(storage))); }, "payload");
    }
    core::LinearImage wide{128, 2, std::vector<float>(128U * 2U * 4U, 1.F)};
    wide.pixels[4] = 1000;
    auto const restored = platform::decode_radiance_hdr(platform::encode_radiance_hdr(wide));
    require(restored.width == 128 && restored.height == 2 && std::abs(restored.pixels[4] - 1000) < 4,
            "HDR encoder needs valid planar RLE scanlines and HDR exponents.");
    core::LinearImage signed_pixels{1U, 2U, {-2.F, .000000125F, 5.F, 1.F, 17.F, -4.F, .25F, 1.F}};
    auto const        encoded = platform::encode_pfm(signed_pixels);
    auto const        decoded = platform::decode_pfm(encoded, false);
    require(decoded.width == 1 && decoded.height == 2 && decoded.pixels == signed_pixels.pixels,
            "PFM memory encoding must preserve signed float bits, RGB channels and vertical orientation.");
    rejects([&] { static_cast<void>(platform::decode_pfm(encoded)); }, "nonnegative");
    signed_pixels.pixels[0] = std::numeric_limits<float>::infinity();
    rejects([&] { static_cast<void>(platform::encode_pfm(signed_pixels)); }, "finite");
    signed_pixels.pixels.pop_back();
    rejects([&] { static_cast<void>(platform::encode_pfm(signed_pixels)); }, "dimensions");
}

void spectra(Path const& root) {
    namespace spectrum = assets::pbrt_spectrum;
    auto const near = [](auto const& value, std::array<float, 3> expected, float tolerance = .00001F) {
        return std::abs(value[0] - expected[0]) < tolerance && std::abs(value[1] - expected[1]) < tolerance &&
               std::abs(value[2] - expected[2]) < tolerance;
    };
    require(near(spectrum::to_rgb(spectrum::constant(.5), spectrum::Use::Reflectance), {.5F, .5F, .5F}),
            "An equal reflectance spectrum must remain neutral under D65.");
    require(near(spectrum::to_rgb(*spectrum::named("stdillum-D65"), spectrum::Use::Radiance), {1, 1, 1}),
            "Named illuminants use PBRT's unit-luminance normalization.");
    require(spectrum::named("stdillum-F12").has_value() && spectrum::named("glass-F11").has_value() &&
                spectrum::named("canon_eos_100d_r").has_value() && !spectrum::named("made-up-spectrum"),
            "Named distributions must come from the complete pinned alias registry.");
    auto const silver = spectrum::conductor_reflectance(*spectrum::named("metal-Ag-eta"), *spectrum::named("metal-Ag-k"));
    auto const copper = spectrum::conductor_reflectance(*spectrum::named("metal-Cu-eta"), *spectrum::named("metal-Cu-k"));
    // Independent NumPy integration of the pinned tables using the sRGB xy
    // primaries. Converting eta/k to RGB before Fresnel misses these by up to
    // 0.00098 (Ag) / 0.00966 (Cu), well outside the tolerance.
    require(near(silver, {.97150988F, .95994237F, .91530508F}) && near(copper, {.95531592F, .63758577F, .53815994F}),
            "Conductor Fresnel must be evaluated spectrally before D65 integration.");
    require(near(spectrum::conductor_reflectance(spectrum::constant(1.5), spectrum::constant(0)), {.04F, .04F, .04F}),
            "Constant optical constants need neutral normal-incidence Fresnel reflectance.");
    std::array const interval{spectrum::Sample{450, .2}, spectrum::Sample{550, .6}};
    auto const       bounded = spectrum::sampled(interval);
    require(bounded.values[89] == 0 && std::abs(bounded.values[140] - .4) < 1e-12 && bounded.values[191] == 0,
            "Authored sampled spectra are linear between samples and zero outside their interval.");
    std::array const unsorted{spectrum::Sample{550, 1}, spectrum::Sample{450, 1}};
    rejects([&] { static_cast<void>(spectrum::sampled(unsorted)); }, "strictly increasing");
    rejects([&] { static_cast<void>(spectrum::blackbody(0)); }, "greater than zero");
    auto const warm = spectrum::to_rgb(spectrum::blackbody(3000), spectrum::Use::Radiance);
    require(near(warm, {.736621F, .351237F, .113215F}, .00002F),
            "PBRT-v4 blackbody spectra preserve peak normalization and warm chromaticity.");

    write(root / "spectra/neutral.spd", "# Reflectance; this file must enter the managed source closure.\n360 .5\n830 .5\n");
    write(root / "spectra.pbrt", R"(WorldBegin
Material "conductor" "spectrum eta" "metal-Ag-eta" "spectrum k" "metal-Ag-k"
Shape "trianglemesh" "point3 P" [0 0 0 1 0 0 0 1 0]
Material "conductor"
Shape "trianglemesh" "point3 P" [0 0 0 1 0 0 0 1 0]
Material "diffuse" "spectrum reflectance" "spectra/neutral.spd"
Shape "trianglemesh" "point3 P" [0 0 0 1 0 0 0 1 0]
Material "diffuse" "spectrum reflectance" [360 .5 830 .5]
Shape "trianglemesh" "point3 P" [0 0 0 1 0 0 0 1 0]
Material "dielectric" "spectrum eta" "glass-BK7"
Shape "trianglemesh" "point3 P" [0 0 0 1 0 0 0 1 0]
Material "conductor" "spectrum eta" "metal-Au-eta" "spectrum k" "metal-Au-k"
Shape "trianglemesh" "point3 P" [0 0 0 1 0 0 0 1 0]
AttributeBegin
AreaLightSource "diffuse" "blackbody L" 6500 "float scale" 3
Shape "trianglemesh" "point3 P" [0 0 0 1 0 0 0 1 0]
AttributeEnd
Material "diffuse" "spectrum reflectance" "spectra/neutral.spd"
Shape "trianglemesh" "point3 P" [0 0 0 1 0 0 0 1 0]
LightSource "point" "blackbody I" 3000 "float scale" 2
LightSource "point" "spectrum I" "stdillum-D65" "float scale" 3
)");
    std::set<Path> observed;
    auto const     source = assets::load_pbrt(root / "spectra.pbrt", [&](Path const& path, auto) { observed.insert(path); });
    require(observed == std::set<Path>{"spectra.pbrt", "spectra/neutral.spd"},
            "Spectral files must be observed once and copied with managed source dependencies.");
    auto const rgb = [](DirectX::XMFLOAT3 v) { return std::array{v.x, v.y, v.z}; };
    require(source.material_sources.size() == 8 && near(rgb(source.material_sources[0].surface->base_color), silver) &&
                near(rgb(source.material_sources[1].surface->base_color), copper),
            "Named Ag and default Cu spectral constants must reach native metallic material F0.");
    require(near(rgb(source.material_sources[2].surface->base_color), {.5F, .5F, .5F}) &&
                near(rgb(source.material_sources[3].surface->base_color), {.5F, .5F, .5F}) &&
                near(rgb(source.material_sources[7].surface->base_color), {.5F, .5F, .5F}),
            "File and inline sampled reflectance must import consistently, including cached file reuse.");
    require(std::abs(source.material_sources[4].surface->interface_ior - 1.51842F) < .0001F &&
                source.material_sources[5].surface->base_color.x == 1,
            "Named glass dispersion and out-of-gamut gold must map to explicit native IOR/RGB approximations.");
    require(std::ranges::any_of(source.diagnostics, [](auto const& message) { return message.find("gamut") != std::string::npos; }),
            "Spectral gamut clipping must be reported.");
    auto const daylight = spectrum::to_rgb(spectrum::blackbody(6500), spectrum::Use::Radiance);
    require(near(rgb(source.material_sources[6].surface->emission), {3 * daylight[0], 3 * daylight[1], 3 * daylight[2]}) &&
                source.lights.size() == 2 && near(rgb(source.lights[0].color), warm) && source.lights[0].intensity == 2 &&
                near(rgb(source.lights[1].color), {1, 1, 1}) && source.lights[1].intensity == 3,
            "Spectral emitted radiance must retain source scale exactly once for mesh and punctual lights.");
    write(root / "spectral-error.pbrt", "WorldBegin\nMaterial \"conductor\" \"spectrum eta\" \"metal-missing-eta\"\n");
    rejects([&] { static_cast<void>(assets::load_pbrt(root / "spectral-error.pbrt")); }, "unknown named spectrum");
    write(root / "spectral-error.pbrt", "WorldBegin\nLightSource \"point\" \"blackbody I\" [3000 2]\n");
    rejects([&] { static_cast<void>(assets::load_pbrt(root / "spectral-error.pbrt")); }, "one temperature");
}

void media(Path const& root) {
    auto const directory = root / "MediumManaged";
    std::filesystem::remove_all(directory);
    auto const original = directory / "Original";
    write(original / "media.pbrt", R"(MakeNamedMedium "Fog" "string type" "homogeneous"
    "rgb sigma_a" [.2 .4 .6] "rgb sigma_s" [.1 .2 .3] "float scale" 2 "float g" .4
MediumInterface "" "Fog"
Camera "perspective"
MediumInterface "" ""
WorldBegin
MakeNamedMaterial "Glass" "string type" "dielectric" "float eta" .763
NamedMaterial "Glass"
AttributeBegin
  MediumInterface "Fog" ""
  Shape "sphere"
AttributeEnd
AttributeBegin
  MediumInterface "" "Fog"
  Shape "sphere"
AttributeEnd
Shape "sphere"
Material "interface"
MediumInterface "Fog" ""
Shape "sphere"
Material "thindielectric" "float eta" 1.3
MediumInterface "Fog"
Shape "sphere"
)");
    auto const source = assets::load_pbrt(original / "media.pbrt");
    require(source.cameras.size() == 1 && source.cameras[0].medium_absorption.x == .4F && source.cameras[0].medium_scattering.z == .6F &&
                source.cameras[0].medium_anisotropy == .4F,
            "The camera must capture its authored exterior medium before subsequent graphics-state changes.");
    require(source.material_sources.size() == 5, "Every physical medium scope must preserve its shape.");
    auto const& a = *source.material_sources[0].surface;
    auto const& b = *source.material_sources[1].surface;
    require(a.interface_ior == .763F && !a.interface_thin && a.thickness_m == 0 && a.medium_interface &&
                a.medium_inside_absorption.y == .8F && a.medium_inside_scattering.z == .6F && a.medium_inside_anisotropy == .4F &&
                b.medium_outside_absorption.y == .8F && b.medium_inside_absorption.y == 0 &&
                source.material_sources[0].key != source.material_sources[1].key && !source.material_sources[2].surface->medium_interface,
            "Relative IOR, scaled coefficients and independently scoped interface sides must survive without inventing glTF thickness.");
    require(source.material_sources[3].surface->null_interface && source.material_sources[3].surface->medium_interface &&
                source.material_sources[4].surface->interface_thin && source.material_sources[4].surface->interface_ior == 1.3F &&
                !source.material_sources[4].surface->medium_interface,
            "Null boundaries and thin dielectrics need explicit semantics; equal medium names are not a transition.");
    auto const project_file = directory / "Project" / "Media.tproject";
    tajs::scene::create_native_project(project_file, "PBRT homogeneous media");
    tajs::scene::NativeProject project(project_file);
    auto                       database = project.asset_store().load_catalog();
    auto const                 baseline = database;
    auto const                 imported =
        assets::apply_native_import(database, assets::read_native_import(original / "media.pbrt", assets::AssetKind::Scene, true),
                                    {.project_root = project_file.parent_path(), .mode = assets::ImportSourceMode::ProjectSource});
    auto const                   snapshot = database.find(imported.asset)->source;
    std::vector<assets::AssetId> ids;
    for (auto const& material : source.material_sources) {
        auto const* record = database.find(snapshot, "material:" + material.key);
        require(record, "Each boundary pair needs a durable native material identity.");
        ids.push_back(record->id);
    }
    auto revisions = tajs::scene::project_asset_revisions(project);
    tajs::scene::write_project_changes(project, baseline, database, revisions);
    std::filesystem::rename(original, directory / "OriginalOffline");
    tajs::scene::NativeProject reopened(project_file);
    database = reopened.asset_store().load_catalog();
    auto const verify = [&] {
        for (std::size_t i = 0; i < ids.size(); ++i) {
            auto const  material = database.resolve_material(ids[i]);
            auto const& expected = *source.material_sources[i].surface;
            auto const* record = database.find(snapshot, "material:" + source.material_sources[i].key);
            require(record && record->id == ids[i] && material.interface_ior == expected.interface_ior &&
                        material.interface_thin == expected.interface_thin && material.null_interface == expected.null_interface &&
                        material.medium_interface == expected.medium_interface &&
                        material.medium_inside_absorption.y == expected.medium_inside_absorption.y &&
                        material.medium_inside_scattering.z == expected.medium_inside_scattering.z &&
                        material.medium_inside_anisotropy == expected.medium_inside_anisotropy &&
                        material.medium_outside_absorption.y == expected.medium_outside_absorption.y &&
                        material.medium_outside_scattering.z == expected.medium_outside_scattering.z &&
                        material.medium_outside_anisotropy == expected.medium_outside_anisotropy,
                    "Offline reopening and managed reimport must preserve oriented physical media and stable source identities.");
        }
    };
    verify();
    auto const reimported = assets::apply_native_import(
        database,
        assets::read_project_import(database, snapshot, assets::AssetKind::Scene, {.existing = imported.asset, .replay_snapshot = true}),
        {.project_root = project_file.parent_path(), .existing = imported.asset, .allow_index_matches = true});
    require(reimported.asset == imported.asset && !reimported.replace_hierarchy,
            "Unchanged managed medium reimport must preserve the composition identity and hierarchy.");
    verify();
    auto const instance = database.create("Medium override", assets::MaterialInstanceAsset{.parent = ids[0]}, "Materials");
    database.set_material_parameter(instance, "interface_ior", std::string_view("0.5"));
    database.set_material_parameter(instance, "medium_inside_scattering", std::string_view("1, 2, 3"));
    auto const  decoded = assets::decode_native_asset(assets::encode_native_asset(*database.find(instance), project_file.parent_path()),
                                                      project_file.parent_path());
    auto const& override = std::get<assets::MaterialInstanceAsset>(*decoded.payload);
    require(override.overridden.test(static_cast<std::size_t>(assets::MaterialProperty::InterfaceIor)) &&
                override.overridden.test(static_cast<std::size_t>(assets::MaterialProperty::MediumInsideScattering)) &&
                override.overridden.count() == 2 && override.overrides.surface.interface_ior == .5F &&
                override.overrides.surface.medium_inside_scattering.z == 3,
            "Appended properties above bit63 must roundtrip as sparse material-instance overrides without aliasing old IDs.");
    assets::MaterialAsset dense;
    dense.surface.medium_inside_scattering.x = std::numeric_limits<float>::max();
    auto const                    dense_parent = database.create("Dense parent", dense, "Materials");
    assets::MaterialInstanceAsset swap{.parent = dense_parent};
    swap.overrides.surface.medium_inside_absorption.x = std::numeric_limits<float>::max();
    swap.overridden.set(static_cast<std::size_t>(assets::MaterialProperty::MediumInsideAbsorption));
    swap.overridden.set(static_cast<std::size_t>(assets::MaterialProperty::MediumInsideScattering));
    auto const swapped = database.create("Swapped density", swap, "Materials");
    require(database.resolve_material(swapped).medium_inside_scattering.x == 0 &&
                database.resolve_material(swapped).medium_inside_absorption.x == std::numeric_limits<float>::max(),
            "Joint medium validation must follow a complete override layer, not an invalid intermediate assignment order.");
    swap.overridden.reset(static_cast<std::size_t>(assets::MaterialProperty::MediumInsideScattering));
    rejects([&] { static_cast<void>(database.create("Overflow density", swap, "Materials")); }, "finite medium extinction");
    for (auto const& bad : {std::pair{"\"float g\" 1", "anisotropy"}, std::pair{"\"rgb sigma_a\" [-1 0 0]", "negative"},
                            std::pair{"\"float scale\" 3.4e38 \"rgb sigma_a\" [2 2 2]", "finite extinction"},
                            std::pair{"\"rgb Le\" [1 0 0]", "volume emission"}}) {
        write(root / "bad-medium.pbrt",
              std::string("WorldBegin\nMakeNamedMedium \"Bad\" \"string type\" \"homogeneous\" ") + bad.first + "\n");
        rejects([&] { static_cast<void>(assets::load_pbrt(root / "bad-medium.pbrt")); }, bad.second);
    }
    write(root / "bad-medium.pbrt", "WorldBegin\nMakeNamedMedium \"\" \"string type\" \"homogeneous\"\n");
    rejects([&] { static_cast<void>(assets::load_pbrt(root / "bad-medium.pbrt")); }, "nonempty quoted name");
    write(root / "bad-medium.pbrt", "WorldBegin\nMediumInterface vacuum\n");
    rejects([&] { static_cast<void>(assets::load_pbrt(root / "bad-medium.pbrt")); }, "quoted medium name");
}
} // namespace

TEST(AssetsPbrtImport, Hair) {
    tajs::test::TestDirectory temp;
    verify_hair(Path(temp.path()));
}

TEST(AssetsPbrtImport, Scene) {
    tajs::test::TestDirectory temp;
    verify_scene(Path(temp.path()));
}

TEST(AssetsPbrtImport, CameraFrames) {
    tajs::test::TestDirectory temp;
    camera_frames(Path(temp.path()));
}

TEST(AssetsPbrtImport, Textures) {
    tajs::test::TestDirectory temp;
    textures(Path(temp.path()));
}

TEST(AssetsPbrtImport, MaterialMaps) {
    tajs::test::TestDirectory temp;
    material_maps(Path(temp.path()));
}

TEST(AssetsPbrtImport, DiffuseTransmission) {
    tajs::test::TestDirectory temp;
    diffuse_transmission(Path(temp.path()));
}

TEST(AssetsPbrtImport, MeshRecovery) {
    tajs::test::TestDirectory temp;
    mesh_recovery(Path(temp.path()));
}

TEST(AssetsPbrtImport, BumpMaps) {
    tajs::test::TestDirectory temp;
    bump_maps(Path(temp.path()));
}

TEST(AssetsPbrtImport, AlphaMaps) {
    tajs::test::TestDirectory temp;
    alpha_maps(Path(temp.path()));
}

TEST(AssetsPbrtImport, Curves) {
    tajs::test::TestDirectory temp;
    curves(Path(temp.path()));
}

TEST(AssetsPbrtImport, Spectra) {
    tajs::test::TestDirectory temp;
    spectra(Path(temp.path()));
}

TEST(AssetsPbrtImport, AbsorptionCurve) {
    tajs::test::TestDirectory temp;
    auto const                root = Path(temp.path());
    auto const                file = root / "filter.pbrt";
    write(file, R"(WorldBegin
MakeNamedMedium "Filter" "string type" "homogeneous"
  "spectrum sigma_a" [360 0 480 0.3 500 1.7 520 0.3 830 0] "rgb sigma_s" [0 0 0] "float scale" 2
Material "interface"
MediumInterface "Filter" ""
Shape "sphere"
)");
    auto const source = assets::load_pbrt(file);
    ASSERT_EQ(source.material_sources.size(), 1U);
    auto const& material = *source.material_sources.front().surface;
    ASSERT_TRUE(material.medium_inside_spectrum);
    auto const& curve = *material.medium_inside_spectrum;
    EXPECT_FLOAT_EQ(curve.coefficients()[500 - assets::pbrt_spectrum::first_wavelength_nm], 3.4F);
    EXPECT_TRUE(curve.matches(material.medium_inside_absorption, {}));
    EXPECT_FALSE(curve.matches(material.medium_inside_absorption, {.1F, 0, 0}));
    auto const filter = curve.transmittance(0);
    EXPECT_NEAR(filter.x, 1, .00001);
    EXPECT_NEAR(filter.y, 1, .00001);
    EXPECT_NEAR(filter.z, 1, .00001);
    assets::AssetDatabase database;
    auto const            id = database.create("Filter", assets::MaterialAsset{.surface = material, .textures = {}}, "Materials");
    auto const            bytes = assets::encode_native_asset(*database.find(id), {});
    auto const            decoded = assets::decode_native_asset(bytes, {});
    auto const&           saved = decoded.get<assets::MaterialAsset>()->surface;
    ASSERT_TRUE(saved.medium_inside_spectrum);
    EXPECT_EQ(saved.medium_inside_spectrum->coefficients(), curve.coefficients());
    EXPECT_TRUE(saved.medium_inside_spectrum->matches(saved.medium_inside_absorption, {}));
}

TEST(AssetsPbrtImport, VolumeDensity) {
    tajs::test::TestDirectory temp;
    auto const                root = Path(temp.path());
    auto const                file = root / "grid.pbrt";
    write(file, R"(WorldBegin
AttributeBegin
  Translate 0 0 1
  MakeNamedMedium "Fog" "string type" "uniformgrid"
    "integer nx" 1 "integer ny" 1 "integer nz" 4 "float density" [0 2 1 3]
    "point3 p0" [-1 -1 -1] "point3 p1" [1 1 1]
    "rgb sigma_a" [.2 .4 .7] "rgb sigma_s" [.1 .2 .3] "float g" .4
AttributeEnd
Material "interface"
MediumInterface "Fog" ""
Shape "sphere"
Translate 0 0 2
Shape "sphere"
)");
    auto const imported = assets::load_pbrt(file);
    ASSERT_EQ(imported.material_sources.size(), 2U);
    auto const& front = imported.material_sources[0];
    auto const& back = imported.material_sources[1];
    EXPECT_NE(front.key, back.key);
    ASSERT_TRUE(front.surface->medium_inside_density && back.surface->medium_inside_density);
    EXPECT_EQ(front.surface->medium_inside_density->grid, back.surface->medium_inside_density->grid);
    EXPECT_FLOAT_EQ(front.surface->medium_inside_density->local_to_unit._43, 0.F);
    EXPECT_FLOAT_EQ(back.surface->medium_inside_density->local_to_unit._43, 1.F);
    auto const project_file = root / "Project" / "Grid.tproject";
    tajs::scene::create_native_project(project_file, "Bounded volume");
    tajs::scene::NativeProject project(project_file);
    auto                       database = project.asset_store().load_catalog();
    auto const                 baseline = database;
    auto const                 result =
        assets::apply_native_import(database, assets::read_native_import(file, assets::AssetKind::Scene, true),
                                    {.project_root = project_file.parent_path(), .mode = assets::ImportSourceMode::ProjectSource});
    auto const* record = database.find(database.find(result.asset)->source, "material:" + front.key);
    ASSERT_NE(record, nullptr);
    auto const id = record->id;
    auto       revisions = tajs::scene::project_asset_revisions(project);
    tajs::scene::write_project_changes(project, baseline, database, revisions);
    tajs::scene::NativeProject reopened(project_file);
    auto const                 saved = reopened.asset_store().load_catalog().resolve_material(id);
    ASSERT_TRUE(saved.medium_inside_density);
    auto const& values = *saved.medium_inside_density->grid;
    EXPECT_EQ(values.density(), (std::vector<float>{0.F, 2.F, 1.F, 3.F}));
    EXPECT_EQ(values.majorant(), 3.F);
    EXPECT_EQ(saved.medium_inside_anisotropy, .4F);
    EXPECT_THROW((assets::DensityGrid({1, 1, 1}, {-1.F})), std::invalid_argument);
    EXPECT_THROW((assets::DensityGrid({1, 1, 1}, {std::numeric_limits<float>::infinity()})), std::invalid_argument);
    EXPECT_THROW((assets::DensityGrid({1, 1, 2}, {1})), std::invalid_argument);
    EXPECT_THROW((assets::DensityGrid({65, 1, 1}, std::vector<float>(65))), std::invalid_argument);
}

TEST(AssetsPbrtImport, Media) {
    tajs::test::TestDirectory temp;
    media(Path(temp.path()));
}

TEST(AssetsPbrtImport, Ply) { ply(); }

TEST(AssetsPbrtImport, Pfm) { pfm(); }

TEST(AssetsPbrtImport, RebuildReflectedBilinearPatchFromFourCorners) {
    tajs::test::TestDirectory temp;
    auto const                path = Path(temp.path()) / "quad.pbrt";
    std::filesystem::create_directories(path.parent_path());
    write(path, R"(WorldBegin
ReverseOrientation
Shape "bilinearmesh" "point3 P" [0 0 0 1 0 0 0 1 0 1 1 0] "point2 uv" [0 0 1 0 0 1 1 1]
)");
    auto const  model = assets::load_pbrt(path);
    auto const& definition = model.mesh_sources.at(0).canonical;
    ASSERT_TRUE(definition);
    std::ostringstream bytes(std::ios::binary);
    assets::write_canonical_mesh_bulk(bytes, *definition);
    std::istringstream input(bytes.str(), std::ios::binary);
    auto               restored = std::make_shared<assets::CanonicalMesh>(assets::read_canonical_mesh_bulk(input, bytes.str().size()));
    auto const         counts = assets::mesh_element_counts(*restored);
    EXPECT_EQ(counts.points, 4U);
    EXPECT_EQ(counts.faces, 1U);
    EXPECT_EQ(counts.corners, 4U);
    EXPECT_EQ(assets::build_mesh_edges(*restored).size(), 4U);
    EXPECT_EQ(assets::canonical_triangle(*restored, 0, 0).corners, (std::array{0U, 2U, 1U}));
    EXPECT_EQ(assets::canonical_triangle(*restored, 0, 1).corners, (std::array{0U, 3U, 2U}));
    auto rebuilt = assets::build_mesh_section(*restored, 0);
    ASSERT_EQ(rebuilt.vertices.size(), 6U);
    EXPECT_FLOAT_EQ(rebuilt.vertices[0].normal.z, -1.F);
    EXPECT_FLOAT_EQ(rebuilt.vertices[0].uv.y, 1.F);
    assets::StaticMeshAsset asset;
    asset.canonical = restored;
    asset.primitives.push_back({.mesh = model.meshes[0]});
    assets::verify_mesh_derivation(asset);
}
