#include "render_fixture.h"
#include "engine/assets/material_edit.h"
#include "engine/assets/native_asset_codec.h"
#include "engine/platform/pfm_image.h"

#include <array>
#include <chrono>
#include <cmath>
#include <format>
#include <iostream>
#include <limits>
#include <numbers>
#include <stdexcept>
#include <string_view>

namespace {
using namespace tajs;
using Vector = std::array<double, 3U>;
constexpr unsigned width = 33U, height = 25U;
constexpr auto     bump_slot =
    static_cast<std::size_t>(assets::MaterialProperty::BumpTexture) - static_cast<std::size_t>(assets::MaterialProperty::BaseColorTexture);
static_assert(static_cast<unsigned>(assets::MaterialProperty::BaseColorTexture) == 39U);
static_assert(static_cast<unsigned>(assets::MaterialProperty::MultiscatterColorTexture) == 61U);
static_assert(static_cast<unsigned>(assets::MaterialProperty::BumpTexture) == 62U);
static_assert(static_cast<unsigned>(assets::MaterialProperty::BumpScale) == 63U);
static_assert(static_cast<unsigned>(assets::MaterialProperty::InterfaceIor) == 64U);
static_assert(assets::material_property_count == 74U && assets::material_texture_count == 24U);

void require(bool condition, char const* message) {
    if (!condition) {
        throw std::runtime_error(message);
    }
}

template <class Action> void require_rejected(Action&& action, char const* message) {
    bool rejected = false;
    try {
        action();
    } catch (std::exception const&) {
        rejected = true;
    }
    require(rejected, message);
}

Vector normalized(Vector value) {
    auto const length = std::hypot(value[0], value[1], value[2]);
    for (auto& component : value) {
        component /= length;
    }
    return value;
}

std::shared_ptr<assets::ImageAsset const> image(float u_slope, float v_slope, float center) {
    constexpr unsigned side = 16U;
    core::LinearImage  pixels{.width = side, .height = side, .pixels = std::vector<float>(side * side * 4U)};
    for (unsigned y = 0U; y < side; ++y) {
        for (unsigned x = 0U; x < side; ++x) {
            auto const value = center + u_slope * ((x + .5F) / side - .5F) + v_slope * ((y + .5F) / side - .5F);
            auto const index = (y * side + x) * 4U;
            pixels.pixels[index] = pixels.pixels[index + 1U] = pixels.pixels[index + 2U] = value;
            pixels.pixels[index + 3U] = 1;
        }
    }
    auto result = std::make_shared<assets::ImageAsset>();
    result->encoded = platform::encode_pfm(pixels);
    return result;
}

void verify_native(std::filesystem::path const& directory) {
    assets::AssetDatabase database;
    auto const            texture = database.create(
        "Signed height", assets::Texture2DAsset{.image = image(1.2F, -.65F, -.3F), .color_space = assets::TextureColorSpace::Linear});
    auto const                        parent = database.create("Bumped surface", assets::MaterialAsset{});
    assets::AssetTextureBinding const binding{.texture = texture,
                                              .texcoord = 1U,
                                              .address_u = assets::TextureAddress::Clamp,
                                              .address_v = assets::TextureAddress::Mirror,
                                              .transform = {.offset = {.2F, -.4F}, .scale = {2, -3}, .rotation = .7F},
                                              .sampling = {.magnification = assets::TextureFilter::Nearest}};
    database.set_material_texture(parent, "bump_texture", binding);
    require(database.set_material_parameter(parent, "bump_scale_m", "-25 cm"), "Signed metre bump edits must be accepted.");
    auto const child = database.create("Bump override", assets::MaterialInstanceAsset{.parent = parent});
    require(database.set_material_parameter(child, "bump_scale_m", "-25 cm"), "An equal-value bump override must be authored.");
    database.set_material_parameter(parent, "bump_scale_m", "10 mm");
    require(database.resolve_material(child).bump_scale == -.25F,
            "The last material mask bit must pin its scalar without colliding with the last texture binding.");
    database.set_material_texture(child, "bump_texture", assets::AssetTextureBinding{});
    require(!database.resolve_material(child).bump_texture.image, "An explicit empty height binding must suppress inheritance.");

    std::vector<assets::AssetRecord> records;
    for (auto const& record : database.records()) {
        records.push_back(assets::decode_native_asset(assets::encode_native_asset(record, directory), directory));
    }
    auto        reopened = assets::AssetDatabase::from_records(records);
    auto const* instance = reopened.find(child)->get<assets::MaterialInstanceAsset>();
    require(instance && instance->overridden.count() == 2U && instance->overridden.test(62U) && instance->overridden.test(63U) &&
                reopened.resolve_material(child).bump_scale == -.25F && !reopened.resolve_material(child).bump_texture.image,
            "Native material roundtrip must retain both upper mask bits, signed scale, and a cleared height map.");
    reopened.set_material_texture(child, "bump_texture", std::nullopt);
    reopened.set_material_parameter(child, "bump_scale_m", std::nullopt);
    auto const resolved = reopened.resolve_material(child);
    require(resolved.bump_scale == .01F && resolved.bump_texture.image && resolved.bump_texture.texcoord == 1U &&
                resolved.bump_texture.transform == binding.transform && resolved.bump_texture.address_u == binding.address_u &&
                resolved.bump_texture.address_v == binding.address_v && resolved.bump_texture.sampling == binding.sampling &&
                resolved.bump_texture.color_space == assets::TextureColorSpace::Linear,
            "Reset must recover the current parent scale and the complete native height binding.");
    require(platform::decode_pfm(resolved.bump_texture.image->encoded, false).pixels.front() < 0.0F,
            "Signed floating-point height samples must survive native texture storage.");
    auto const before = reopened.find(child)->revision;
    require_rejected([&] { reopened.set_material_parameter(child, "bump_scale_m", "nan"); }, "Nonfinite bump scales must be rejected.");
    require_rejected([&] { reopened.set_material_texture(child, "bump_scale_m", binding); },
                     "A scalar appended after texture properties must not be accepted by the texture API.");
    require_rejected([&] { reopened.set_material_parameter(child, "bump_texture", "1"); },
                     "A height map must not be accepted by the scalar API.");
    require(reopened.find(child)->revision == before, "Rejected bump edits must preserve the material revision.");
    auto invalid = reopened.resolve_authored_material(parent);
    invalid.surface.bump_scale = std::numeric_limits<float>::infinity();
    require_rejected([&] { reopened.replace(parent, invalid); }, "Programmatic bump scale edits must enforce finite metres.");
    assets::MeshAsset no_uv;
    no_uv.texcoord_mask = 0U;
    require_rejected([&] { assets::validate_material_geometry(no_uv, resolved); },
                     "Height maps must require their selected UV channel on shaded surfaces.");
    reopened.validate();
}

std::shared_ptr<assets::MeshAsset const> sheet(float curvature = 0) {
    auto       result = std::make_shared<assets::MeshAsset>();
    auto const z = -std::sqrt(1.F - curvature * curvature);
    result->vertices = {
        {.position = {-1, -1, 0}, .normal = {-curvature, 0, z}, .uv = {0, 0}, .tangent = {1, 0, 0, 1}, .uv1 = {0, 0}},
        {.position = {1, -1, 0}, .normal = {curvature, 0, z}, .uv = {1, 0}, .tangent = {1, 0, 0, 1}, .uv1 = {0, 1}},
        {.position = {1, 1, 0}, .normal = {curvature, 0, z}, .uv = {1, 1}, .tangent = {1, 0, 0, 1}, .uv1 = {1, 1}},
        {.position = {-1, 1, 0}, .normal = {-curvature, 0, z}, .uv = {0, 1}, .tangent = {1, 0, 0, 1}, .uv1 = {1, 0}},
    };
    result->indices = {0, 2, 1, 0, 3, 2};
    result->min = {-1, -1, 0};
    result->max = {1, 1, 0};
    result->texcoord_mask = 3U;
    return result;
}

void expect_normal(renderer::Renderer& viewer, Vector expected, char const* context, unsigned mode) {
    auto const actual = viewer.capture_linear(renderer::Output::Normals);
    auto const offset = (static_cast<std::size_t>(actual.height / 2U) * actual.width + actual.width / 2U) * 4U;
    for (unsigned component = 0U; component < 3U; ++component) {
        if (!std::isfinite(actual.pixels[offset + component]) || std::abs(actual.pixels[offset + component] - expected[component]) > .002) {
            throw std::runtime_error(std::format("{} provider {} component {}: got {}, expected {}.", context, mode, component,
                                                 actual.pixels[offset + component], expected[component]));
        }
    }
    require(viewer.capture_surface_ids().pixels[static_cast<std::size_t>(height / 2U) * width + width / 2U] == 73U,
            "Bump mapping must preserve the source geometry's covered entity.");
}

void verify_rendering(graphics::Device& device, std::filesystem::path const& shaders) {
    renderer::Renderer viewer(device, shaders);
    viewer.resize(width, height);
    auto world = test::world();
    world.camera = {.position = {0, 0, -4}};
    auto section = test::section(73U);
    section.mesh = sheet();
    section.authored_outward_normals = false;
    section.material.bump_texture.image = image(1.2F, -.65F, -.3F);
    section.material.bump_texture.color_space = assets::TextureColorSpace::Linear;
    section.material.bump_texture.address_u = section.material.bump_texture.address_v = assets::TextureAddress::Clamp;
    section.material.bump_scale = .4F;
    world.sections = {section};
    auto& surface = world.sections.front();
    auto& material = surface.material;

    auto const check = [&](Vector expected, char const* context) {
        std::cout << context << '\n' << std::flush;
        static_cast<void>(test::publish(viewer, world, true));
        for (unsigned mode = 0U; mode < 3U; ++mode) {
            renderer::FrameOptions options;
            options.output = renderer::Output::Normals;
            options.ambient_occlusion = false;
            options.visibility_buffer = mode == 1U;
            options.software_primary = mode == 2U;
            viewer.draw(world.camera, options);
            expect_normal(viewer, expected, context, mode);
        }
    };

    // h(x,y) = s[-.3 + 1.2(x/2) - .65(y/2)], directed along -Z.
    // Its analytic normal is (-dh/dx, -dh/dy, -1), independent of triangle size,
    // pixel derivatives, tangent normalization, and the height sample's sign.
    check(normalized({-.4 * 1.2 / 2, .4 * .65 / 2, -1}), "Signed metre height ramp");
    world.camera.position = {0, 0, 4};
    world.camera.yaw = std::numbers::pi_v<float>;
    check(normalized({.4 * 1.2 / 2, -.4 * .65 / 2, 1}), "Two-sided height uses the same physical displaced surface");
    world.camera = {.position = {0, 0, -4}};
    test::set_scale(surface, {3, .5F, 2});
    check(normalized({-.4 * 1.2 / 6, .4 * .65, -1}), "Nonuniform world scale preserves physical height");

    material.bump_texture.texcoord = 1U;
    float const angle = .6F, u_scale = 1.2F, v_scale = -.7F;
    float const a00 = std::cos(angle) * u_scale, a01 = -std::sin(angle) * v_scale;
    float const a10 = std::sin(angle) * u_scale, a11 = std::cos(angle) * v_scale;
    material.bump_texture.transform = {
        .offset = {.5F - .5F * (a00 + a01), .5F - .5F * (a10 + a11)}, .scale = {u_scale, v_scale}, .rotation = angle};
    material.bump_scale = -.35F;
    test::set_scale(surface, {2, .75F, 1});
    auto const dhdu = -.35 * (1.2 * a00 - .65 * a10);
    auto const dhdv = -.35 * (1.2 * a01 - .65 * a11);
    // UV1 swaps the original axes before the image's rotation and mirror.
    check(normalized({-dhdv / 4, -dhdu / 1.5, -1}), "UV1 rotation, reflection and negative height scale");

    material.bump_texture.transform.scale = {0, 1};
    check({0, 0, -1}, "Degenerate height UVs retain the shading normal");
    material.bump_texture.transform = {};
    material.bump_texture.texcoord = 0;
    material.bump_scale = 0;
    check({0, 0, -1}, "Zero height scale disables bump");
    material.bump_scale = 1;
    material.bump_texture.image = image(0, 0, -2);
    check({0, 0, -1}, "Constant signed height retains planar normals");
    material.bump_texture.image.reset();
    check({0, 0, -1}, "Absent height binding retains authored normals");

    test::set_scale(surface, {1, 1, 1});
    surface.mesh = sheet(.3F);
    material.bump_texture.image = image(1.2F, -.65F, -.3F);
    material.bump_scale = .5F;
    auto const curvature = .6 / std::sqrt(1.0 - .3 * .3);
    auto const curved = normalized({-.5 * 1.2 / (2 - .15 * curvature), .5 * .65 / 2, -1});
    check(curved, "Smooth normals include signed height times normal derivatives");

    auto asymmetric = std::make_shared<assets::MeshAsset>(*sheet());
    for (auto& vertex : asymmetric->vertices) {
        auto const x = vertex.position.x < 0 ? -.4F : .7F;
        vertex.normal = {x, 0, -std::sqrt(1.F - x * x)};
    }
    surface.mesh = asymmetric;
    test::set_scale(surface, {3, .5F, 2});
    world.camera.position.x = -.9F; // Off-center u=.35, v=.5 on the six-metre-wide plane.
    auto const   left = normalized({-.4 / 3, 0, -std::sqrt(1 - .4 * .4) / 2});
    auto const   right = normalized({.7 / 3, 0, -std::sqrt(1 - .7 * .7) / 2});
    Vector const interpolated{std::lerp(left[0], right[0], .35), 0, std::lerp(left[2], right[2], .35)};
    auto const   smooth = normalized(interpolated);
    // The 2D normal field turns in the XZ plane. Its unit tangent is (-nz,0,nx),
    // and its angular derivative is the projected vertex-normal delta / |N|.
    Vector const smooth_tangent{-smooth[2], 0, smooth[0]};
    auto const   angular_derivative = ((right[0] - left[0]) * smooth_tangent[0] + (right[2] - left[2]) * smooth_tangent[2]) /
                                      std::hypot(interpolated[0], interpolated[2]);
    auto const   local_height = .5 * (-.3 + 1.2 * (.35 - .5));
    auto const   tangent_length = -6 * smooth[2] + local_height * angular_derivative;
    auto const   slope = .5 * 1.2 / tangent_length;
    check(normalized({smooth[0] - slope * smooth_tangent[0], .5 * .65, smooth[2] - slope * smooth_tangent[2]}),
          "Off-center curved normals retain parity under nonuniform scale");
    material.bump_texture.image.reset();
    check(smooth, "Unbumped smooth normals use the same transformed vertex interpolation");

    auto missing_normals = std::make_shared<assets::MeshAsset>(*sheet());
    for (auto& vertex : missing_normals->vertices) {
        vertex.normal = {};
    }
    surface.mesh = missing_normals;
    check({0, 0, -1}, "Missing vertex normals retain the geometric fallback");

    surface.mesh = sheet();
    test::set_scale(surface, {1, 1, 1});
    world.camera.position.x = 0;
    material.bump_texture.image = image(1.2F, -.65F, -.3F);
    auto const base = normalized({-.5 * 1.2 / 2, .5 * .65 / 2, -1});
    auto       normal_map = std::make_shared<assets::ImageAsset>();
    normal_map->encoded = platform::encode_pfm({.width = 1U, .height = 1U, .pixels = {.8F, .5F, .9F, 1}});
    material.normal_texture.image = normal_map;
    material.normal_texture.color_space = assets::TextureColorSpace::Linear;
    auto const tangent = normalized({1 - base[0] * base[0], -base[0] * base[1], -base[0] * base[2]});
    check(normalized({.6 * tangent[0] + .8 * base[0], .6 * tangent[1] + .8 * base[1], .6 * tangent[2] + .8 * base[2]}),
          "Tangent normal maps layer over the physically bumped base");
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    auto const directory = std::filesystem::temp_directory_path() /
                           ("TajsBumpMapping-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    try {
        if (argc < 2) {
            throw std::invalid_argument("Provide the staged asset directory.");
        }
        bool warp = true;
        auto validation = graphics::ValidationMode::Default;
        for (int i = 2; i < argc; ++i) {
            std::wstring_view const option(argv[i]);
            if (option == L"--hardware") {
                warp = false;
            } else if (option == L"--debug-layer") {
                validation = graphics::ValidationMode::Api;
            } else if (option == L"--validate") {
                validation = graphics::ValidationMode::Gpu;
            } else {
                throw std::invalid_argument("Unknown bump-test option.");
            }
        }
        std::filesystem::create_directories(directory);
        verify_native(directory);
        graphics::Device device(warp, validation);
        verify_rendering(device, argv[1]);
        device.wait_idle();
        std::filesystem::remove_all(directory);
        std::cout << "Native bump inheritance, signed physical heights, UV transforms and raster/VisBuffer/ray normals passed.\n";
        return 0;
    } catch (std::exception const& error) {
        std::error_code ignored;
        std::filesystem::remove_all(directory, ignored);
        std::cerr << error.what() << '\n';
        return 1;
    }
}
