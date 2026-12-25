#include "tests/support/environment.h"
#include "engine/renderer/frame/frame_plan.h"
#include "editor/render_preferences.h"
#include "editor/workspace_layout.h"
#include "engine/assets/derived_data_preferences.h"
#include "engine/project/native_project.h"
#include "engine/scene/render_settings.h"
#include "engine/scene/document.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <limits>
#include <stdexcept>

namespace {

using namespace tajs;

void expect(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

template <class F> void expect_invalid(F&& action, const char* message) {
    try {
        action();
    } catch (const std::invalid_argument&) {
        return;
    }
    throw std::runtime_error(message);
}

void check_editor(const std::filesystem::path& root) {
    const auto path = root / "editor.ini";
    std::ofstream(path, std::ios::binary | std::ios::trunc)
        << "\xEF\xBB\xBFgpu_timings=0\nrealtime_viewport=0\nalways_meters=0\nvsync=false\nframe_limit=120\n"
        << "camera_speed_mps=3.4\noutliner_width=271\ndetails_width=403\nswap_sides=1\n"
        << "right_dock_width=318\ncontent_dock=bottom\nleft_dock_tab=content\n";
    auto preferences = editor::load_editor_preferences(path);
    expect(!preferences.gpu_timings && !preferences.vsync && preferences.frame_limit == 120 && preferences.camera_speed_mps == 3.4f,
           "Editor schema must read existing boolean and numeric INI values.");
    expect(preferences.workspace.left_dock_width == 403 && preferences.workspace.right_dock_width == 318 &&
               preferences.workspace.outliner_dock == editor::DockSide::Right &&
               preferences.workspace.details_dock == editor::DockSide::Left &&
               preferences.workspace.left_dock_tab == editor::DockPanel::Content,
           "Legacy layout migration must retain explicit overrides and side swapping.");
    const auto schema = editor::editor_setting_schema();
    expect(!std::ranges::contains(schema, "realtime_viewport", &editor::EditorSetting::key), "Viewport rendering is always live.");
    const auto limit = std::ranges::find(schema, "frame_limit", &editor::EditorSetting::key);
    expect(limit != schema.end(), "Frame limit must be discoverable.");
    expect_invalid([&] { editor::edit_editor_setting(preferences, *limit, "1001"); },
                   "Editor frame limit must reject input outside the schema.");
    expect(preferences.frame_limit == 120, "Rejected input must preserve the authored value.");
    editor::edit_editor_setting(preferences, *limit, std::nullopt);
    auto const units = std::ranges::find(schema, "distance_unit", &editor::EditorSetting::key);
    ASSERT_NE(units, schema.end());
    EXPECT_EQ(preferences.distance_unit, editor::DistanceUnit::Meters);
    editor::edit_editor_setting(preferences, *units, "cm");
    editor::select_dock_panel(preferences.workspace, editor::DockPanel::Outliner, editor::DockSide::Bottom);
    editor::select_dock_panel(preferences.workspace, editor::DockPanel::Diagnostics, editor::DockSide::Right);
    editor::select_dock_panel(preferences.workspace, editor::DockPanel::OutputLog, editor::DockSide::Left);
    editor::move_dock_tab_before(preferences.workspace, editor::DockPanel::Diagnostics, editor::DockPanel::Details);
    preferences.floating_panels[static_cast<unsigned>(editor::DockPanel::Details)] = core::Rect{-1200.F, 50.F, 420.F, 620.F};
    preferences.workspace.starred_outputs = "|lighting||shadow-map|";
    editor::save_editor_preferences(path, preferences);
    const auto reopened = editor::load_editor_preferences(path);
    EXPECT_EQ(reopened.distance_unit, editor::DistanceUnit::Centimeters);
    expect(reopened.frame_limit == 0 && reopened.workspace == preferences.workspace,
           "Reset should persist the default without changing layout.");
    EXPECT_EQ(reopened.floating_panels, preferences.floating_panels);
}

TEST(EditorWorkspaceLayout, AllPanelsCanMoveAndKeepTabOrderOnEveryEdge) {
    using namespace tajs::editor;
    RECT const client{0, 0, 1600, 900};
    for (auto const side : {DockSide::Left, DockSide::Right, DockSide::Bottom}) {
        WorkspacePreferences preferences;
        for (auto const panel :
             {DockPanel::Outliner, DockPanel::Details, DockPanel::Content, DockPanel::OutputLog, DockPanel::Diagnostics}) {
            select_dock_panel(preferences, panel, side);
            auto const layout = workspace_layout(client, preferences, false);
            EXPECT_FALSE(IsRectEmpty(&dock_panel_region(layout, panel)));
            EXPECT_EQ(dock_panel_side(preferences, panel), side);
        }
        move_dock_tab_before(preferences, DockPanel::Diagnostics, DockPanel::Outliner);
        auto const  layout = workspace_layout(client, preferences, false);
        auto const& group = side == DockSide::Left ? layout.left_dock : side == DockSide::Right ? layout.right_dock : layout.bottom_dock;
        EXPECT_EQ(group.count, 5U);
        EXPECT_EQ(group.panels.front(), DockPanel::Diagnostics);
        EXPECT_EQ(group.active, DockPanel::Diagnostics);

        std::bitset<5> floating;
        floating.set(static_cast<unsigned>(DockPanel::Diagnostics));
        auto const detached = workspace_layout(client, preferences, false, floating);
        EXPECT_TRUE(IsRectEmpty(&dock_panel_region(detached, DockPanel::Diagnostics)));
        auto const& remaining = side == DockSide::Left    ? detached.left_dock
                                : side == DockSide::Right ? detached.right_dock
                                                          : detached.bottom_dock;
        EXPECT_EQ(remaining.count, 4U);
        EXPECT_EQ(remaining.active, DockPanel::Outliner);
    }
}

void check_cache(const std::filesystem::path& root) {
    const auto path = root / "engine-preferences.json";
    const auto cache = std::filesystem::absolute(root / L"cache-\u0141");
    const auto schema = assets::derived_data_setting_schema();
    const auto directory = std::ranges::find(schema, "derived_data.directory", &assets::DerivedDataSetting::key);
    const auto budget = std::ranges::find(schema, "derived_data.budget_bytes", &assets::DerivedDataSetting::key);
    expect(directory != schema.end() && budget != schema.end(), "Cache settings must be discoverable.");
    expect(core::format_setting_constraint(*budget) == "at least 1",
           "The cache schema must report the lower bound without rounding the implicit 64-bit type limit.");
    assets::DerivedDataPreferences preferences{cache, std::numeric_limits<std::uint64_t>::max(), false};
    assets::save_derived_data_preferences(preferences, path);
    expect(assets::load_derived_data_preferences(path).preferences == preferences,
           "Engine settings must round-trip UTF-8 paths and full-width byte counts.");
    expect_invalid([&] { assets::set_derived_data_setting(preferences, *directory, std::filesystem::path(L"relative")); },
                   "The engine schema must reject a relative cache directory.");
    expect_invalid([&] { assets::set_derived_data_setting(preferences, *budget, std::uint64_t{0}); },
                   "The engine schema must reject a zero cache budget.");
    assets::set_derived_data_setting(preferences, *budget, std::nullopt);
    expect(preferences.directory == cache && preferences.budget_bytes == 4ull * 1024 * 1024 * 1024,
           "Reset must use the default budget without changing the selected directory.");
    const auto override = (cache / "session").wstring();
    expect(_wputenv_s(L"TAJSENGINE_DERIVED_DATA", override.c_str()) == 0, "Configure a process-local directory override.");
    const auto effective = assets::effective_derived_data_options(preferences);
    expect(effective.directory == (cache / "session").make_preferred() && !effective.enabled,
           "The session cache path overrides the Engine Preference without enabling a disabled cache.");
}

void check_render() {
    auto const schema = scene::render_setting_schema();
    auto const index_of = [&](std::string_view key) {
        auto const field = std::ranges::find(schema, key, &scene::RenderSettingDefinition::key);
        expect(field != schema.end(), "Every project render control must be discoverable.");
        return static_cast<std::size_t>(field - schema.begin());
    };
    auto const project_scope = static_cast<core::SettingScopeMask>(core::SettingScope::Project);
    expect(std::ranges::all_of(schema, [&](auto const& field) { return field.scopes == project_scope; }),
           "Render values have one project owner without layers or profile scopes.");
    scene::RenderSettings settings;
    expect(scene::render_setting_is_default(settings, index_of("ao_radius_m")), "A shipped value needs no reset affordance.");
    expect(!scene::edit_render_setting(settings, "ao_radius_m", std::nullopt), "Resetting a shipped value must be a no-op.");
    expect(scene::edit_render_setting(settings, "ao_radius_m", "125 cm") && settings.ao_radius == 1.25F,
           "Render distances must convert authored units before storage.");
    expect(!scene::render_setting_is_default(settings, index_of("ao_radius_m")), "A changed concrete value needs a reset affordance.");
    expect_invalid([&] { scene::edit_render_setting(settings, "ao_radius_m", "11 m"); },
                   "Converted distances must respect the setting's range.");
    expect(settings.ao_radius == 1.25F, "Rejected input must leave the value unchanged.");
    expect(scene::edit_render_setting(settings, "ao_radius_m", std::nullopt) && settings.ao_radius == 1.15F &&
               scene::render_setting_is_default(settings, index_of("ao_radius_m")),
           "Reset restores the shipped value and clears the reset affordance.");

    scene::edit_render_setting(settings, "shadow_filter", "filtered");
    scene::edit_render_setting(settings, "terrain_cell_proxies", "true");
    scene::edit_render_setting(settings, "paged_local_shadows", "true");
    scene::edit_render_setting(settings, "ray_geometry_mode", "split_deformations");
    expect(settings.gpu_shadow_culling && tajs::renderer::ProjectRenderPlan(settings).inactive_reason("gpu_shadow_culling").empty(),
           "Map culling starts enabled with filtered shadows.");
    scene::edit_render_setting(settings, "primary_visibility", "software_ray");
    expect(tajs::renderer::ProjectRenderPlan(settings).inactive_reason("wave_culling").empty(),
           "Lights can use GPU compaction independently of the camera.");
    scene::edit_render_setting(settings, "gpu_shadow_culling", "false");
    expect(!tajs::renderer::ProjectRenderPlan(settings).inactive_reason("wave_culling").empty(),
           "A software camera and direct shadow draws have no culling waves.");
    scene::edit_render_setting(settings, "wave_culling", "false");
    scene::edit_render_setting(settings, "mesh_light_sampling", "true");
    scene::edit_render_setting(settings, "spectral_absorption", "true");
    scene::edit_render_setting(settings, "direct_light_sampling", "reservoir_reuse");
    scene::edit_render_setting(settings, "ao_method", "ray_traced");
    scene::edit_render_setting(settings, "ao_enabled", "false");
    expect(!settings.ao_enabled && settings.ao_method == scene::AmbientOcclusionMethod::RayTraced,
           "Disabling an effect must retain its selected method.");
    scene::edit_render_setting(settings, "lighting_transport", "path");
    scene::edit_render_setting(settings, "primary_visibility", "software_ray");
    scene::edit_render_setting(settings, "path_sample_limit", "20000");
    scene::edit_render_setting(settings, "path_max_bounces", "24");
    scene::edit_render_setting(settings, "path_seed", "10101");
    scene::edit_render_setting(settings, "path_fixed_lod", "true");
    scene::edit_render_setting(settings, "path_mesh_error_m", "0.025");
    scene::edit_render_setting(settings, "path_restart_at_target", "true");
    scene::edit_render_setting(settings, "path_samples_per_frame", "2");
    scene::edit_render_setting(settings, "path_denoise", "true");
    scene::edit_render_setting(settings, "path_continuous", "true");
    scene::edit_render_setting(settings, "probe_updates_per_frame", "17");
    auto const reopened = scene::decode_render_settings(scene::encode_render_settings(settings));
    expect(reopened == settings, "Concrete path, retained method and scheduling values must round-trip exactly.");
    auto const frame = renderer::frame_options(reopened);
    expect(frame.terrain_cell_proxies, "Distant terrain proxy settings must reach the viewport.");
    expect(frame.ray_geometry_mode == scene::RayGeometryMode::SplitDeformations, "Ray geometry mode must survive project serialization.");
    expect(!frame.wave_culling && !frame.gpu_shadow_culling, "Scalar camera culling and direct shadow draws must survive serialization.");
    expect(!tajs::renderer::ProjectRenderPlan(settings).inactive_reason("gpu_shadow_culling").empty(),
           "Path transport does not consume shadow maps.");
    expect(frame.mesh_light_sampling && frame.spectral_absorption &&
               frame.direct_light_sampling == scene::DirectLightSampling::ReservoirReuse,
           "Opt-in path estimators must survive project serialization.");
    expect(frame.technique == renderer::Technique::Filtered && frame.paged_local_shadows,
           "Filtered maps must preserve shadow paging across a settings round trip.");
    expect(frame.path_transport && frame.software_primary() && frame.path_seed == 10101 && frame.path_mesh_error_m == .025F &&
               frame.reference_samples == 20000 && frame.reference_bounces == 24 && frame.reference_samples_per_frame == 2.F &&
               frame.reference_denoise && frame.continuous_reference && frame.probe_updates_per_frame == 17,
           "The renderer must receive the concrete path and probe controls.");

    for (std::size_t index = 0; index < schema.size(); ++index) {
        auto const& field = schema[index];
        if (auto const* choices = std::get_if<core::SettingChoices>(&field.constraint)) {
            expect(field.choice_labels.size() == choices->size(), "Each named method needs a matching human-readable choice label.");
            for (auto const choice : *choices) {
                scene::edit_render_setting(settings, field.key, choice);
                expect(std::get<std::string>(scene::render_setting_value(settings, index)) == choice &&
                           scene::decode_render_settings(scene::encode_render_settings(settings)) == settings,
                       "Every exposed method must survive native encoding as its stable named value.");
            }
            auto const before = settings;
            expect_invalid([&] { scene::edit_render_setting(settings, field.key, "unsupported_method"); },
                           "Unknown methods must fail before editing.");
            expect(settings == before, "A rejected method must not change any other setting.");
        }
    }
    expect_invalid([&] { scene::edit_render_setting(settings, "path_transport", "true"); },
                   "Legacy settings are migrated at the document boundary, not accepted as hidden current controls.");
}

std::string read_text(std::filesystem::path const& path) { return tajs::project::ObjectReader(path).snapshot(true).descriptor; }

void write_text(std::filesystem::path const& path, std::string const& text) {
    auto const                  header = tajs::project::ObjectReader(path).snapshot(true);
    tajs::project::CatalogWrite write(path, false, header.generation);
    write.descriptor(text);
    write.commit();
}

void check_render_pipeline_settings(std::filesystem::path const& root) {
    scene::ProjectRenderSettings settings{
        .values = scene::decode_render_settings(
            R"({"primary_visibility":"raster","gpu_occlusion_culling":true,"reconstruction_enabled":true,"reconstruction_method":"fsr","fsr_quality":"balanced","fsr_fallback":"taa","fsr_sharpness":0.75,"frame_generation":true})")};
    auto const frame = renderer::frame_options(settings.values);
    expect(frame.visibility_buffer() && frame.gpu_occlusion_culling && frame.depth_prediction == renderer::DepthPrediction::Enabled &&
               frame.fsr_quality == 3U && frame.fsr_sharpness == 0.75F && frame.temporal_antialiasing && frame.frame_generation,
           "Concrete visibility and reconstruction methods must reach the renderer, including the selected FSR fallback.");

    expect(scene::edit_render_setting(settings.values, "direct_light_sampling", "spatial_reservoir") &&
               settings.values.direct_light_sampling == scene::DirectLightSampling::SpatialReservoir,
           "Selecting Spatial reservoir must retain the choice even while path lighting is inactive.");
    // Sparse descriptors acquire the shipped contribution defaults. Saving
    // writes the entire concrete mask, including retained inactive values.
    constexpr std::array switches{"surface_emission",   "direct_diffuse", "direct_specular",    "environment_lighting",
                                  "visible_background", "transmission",   "participating_media"};
    for (auto key : switches) {
        SCOPED_TRACE(key);
        EXPECT_TRUE(scene::edit_render_setting(settings.values, key, "false"));
        auto reset = settings.values;
        EXPECT_TRUE(scene::edit_render_setting(reset, key, std::nullopt));
        EXPECT_TRUE(nlohmann::json::parse(scene::encode_render_settings(reset)).at(key).get<bool>());
    }
    EXPECT_TRUE(scene::edit_render_setting(settings.values, "specular_indirect", "ray_traced"));
    EXPECT_TRUE(scene::edit_render_setting(settings.values, "specular_indirect_enabled", "false"));
    auto const path = root / "pipeline" / assets::asset_id_string(assets::new_asset_id()) / "Pipeline.tproject";
    scene::create_native_project(path, "Pipeline settings");
    scene::NativeProject project(path);
    auto const           write = project.settings_write(settings);
    project.write({}, std::span(&write, 1U));
    scene::NativeProject const reopened(path);
    expect(reopened.descriptor().render_settings == settings && scene::open_scene(path).render_settings == settings.values,
           "Opening the project or its Level must retain the same concrete render settings.");
    auto const json = nlohmann::json::parse(read_text(path));
    expect(json.at("schema_version") == 4 && json.contains("render_settings") && !json.contains("render_defaults") &&
               !json.contains("quality_profiles") && !json.contains("quality_profile"),
           "New project storage must contain one settings object without legacy layer keys.");
    expect(json.at("render_settings").size() == scene::render_setting_schema().size() &&
               json.at("render_settings").at("shadow_method") == "shadow_maps" &&
               json.at("render_settings").at("shadow_filter") == "hard" && json.at("render_settings").at("ao_enabled") == true,
           "Saving concrete values includes values equal to shipped defaults, preventing default changes from changing saved projects.");

    for (auto key : switches)
        EXPECT_EQ(json.at("render_settings").at(key), false);
    EXPECT_EQ(json.at("render_settings").at("specular_indirect_enabled"), false);
    EXPECT_EQ(json.at("render_settings").at("specular_indirect"), "ray_traced");
    expect(json.at("render_settings").at("direct_light_sampling") == "spatial_reservoir",
           "Spatial reservoir must use its stable project name.");
    auto restored = reopened.descriptor().render_settings.values;
    scene::edit_render_setting(restored, "lighting_transport", "path");
    expect(renderer::frame_options(restored).direct_light_sampling == scene::DirectLightSampling::SpatialReservoir,
           "Enabling path lighting must forward the saved spatial sampling choice.");
    expect(scene::edit_render_setting(restored, "direct_light_sampling", std::nullopt) &&
               restored.direct_light_sampling == scene::DirectLightSampling::Exhaustive,
           "Resetting direct light sampling must restore all lights.");

    constexpr std::array invalid_values{
        std::pair{"primary_visibility", "visibility_buffer"},
        std::pair{"primary_visibility", "forward_control"},
        std::pair{"shadow_method", "near_rays_far_maps"},
        std::pair{"shadow_method", "filtered"},
        std::pair{"shadow_filter", "ray_traced"},
        std::pair{"diffuse_indirect", "screen_then_probes"},
        std::pair{"specular_indirect", "screen_then_rays"},
        std::pair{"direct_light_sampling", "spatial"},
        std::pair{"fsr_quality", "6"},
        std::pair{"fsr_quality", "off"},
        std::pair{"fsr_fallback", "fsr"},
        std::pair{"descriptor_binding", "bindless"},
        std::pair{"fsr_sharpness", "-0.01"},
        std::pair{"fsr_sharpness", "1.01"},
        std::pair{"fsr_sharpness", "nan"},
        std::pair{"fsr_sharpness", "inf"},
        std::pair{"path_max_bounces", "200"},
        std::pair{"path_seed", "16777216"},
        std::pair{"path_mesh_error_m", "-1"},
        std::pair{"path_sample_limit", "1048577"},
        std::pair{"path_sample_limit", "4294967296"},
        std::pair{"path_samples_per_frame", "0"},
        std::pair{"path_samples_per_frame", "-0.25"},
        std::pair{"path_samples_per_frame", "0.001"},
        std::pair{"path_samples_per_frame", "32.5"},
        std::pair{"path_samples_per_frame", "nan"},
        std::pair{"path_samples_per_frame", "1e100"},
    };
    for (auto const& [key, value] : invalid_values) {
        auto const before = settings;
        expect_invalid([&] { scene::edit_render_setting(settings.values, key, value); },
                       "Unsupported methods and invalid numeric values must fail before a concrete settings edit.");
        expect(settings == before, "Rejected settings edits must be atomic.");
    }
    for (auto const invalid :
         {R"({"surface_emission":1})", R"({"transmission":"false"})", R"({"fsr_quality":3})", R"({"ao_enabled":1})",
          R"({"primary_visibility":"mesh_shader"})", R"({"path_max_bounces":1.5})", R"({"fsr_sharpness":1.01})",
          R"({"shadow_ray_distance_m":12})", R"({"hardware_ray_tracing":true})", R"({"descriptor_binding":"bounded"})",
          R"({"descriptor_binding":"automatic"})", R"({"future_unknown":false})", R"({"path_sample_limit":4294967296})",
          R"({"path_samples_per_frame":1e100})", R"({"path_samples_per_frame":"0.25"})", R"({"path_samples_per_frame":0})"}) {
        expect_invalid([&] { static_cast<void>(scene::decode_render_settings(invalid)); },
                       "Native settings must reject incompatible types, unknown keys and unsupported methods.");
    }
    expect(scene::decode_render_settings(R"({"path_samples_per_frame":16})").path_samples_per_frame == 16.F,
           "A whole sample rate must round-trip without loss.");
}

void check_project_schema(std::filesystem::path const& root) {
    auto const path = root / "schema" / "Study.tproject";
    scene::create_native_project(path, "Study");
    auto const saved = nlohmann::json::parse(read_text(path));
    auto       old = saved;
    old["schema_version"] = 3;
    auto const bytes = old.dump();
    write_text(path, bytes);
    EXPECT_THROW(static_cast<void>(scene::NativeProject(path)), std::exception);
    EXPECT_EQ(read_text(path), bytes);
    for (auto const& invalid : {"render_defaults", "quality_profiles", "quality_profile"}) {
        auto mixed = saved;
        mixed[invalid] = invalid == std::string_view("quality_profile") ? nlohmann::json("") : nlohmann::json::object();
        write_text(path, mixed.dump());
        bool rejected = false;
        try {
            static_cast<void>(scene::NativeProject(path));
        } catch (std::exception const&) {
            rejected = true;
        }
        expect(rejected, "Scene storage must not accept ambiguous legacy render layers.");
    }
    write_text(path, saved.dump(2) + "\n");
}

void check_diagnostics(std::filesystem::path const& root) {
    scene::DiagnosticsSettings settings;
    auto const                 defaults = settings;
    auto const                 schema = scene::diagnostics_setting_schema();
    expect(!schema.empty() && !settings.dred_breadcrumbs && !settings.adlx_telemetry && !settings.ray_counters,
           "Optional driver and shader instrumentation must be opt-in defaults.");
    for (std::size_t i = 0; i < schema.size(); ++i) {
        expect(scene::diagnostics_setting_is_default(settings, i), "Every new project diagnostics field starts at its shipped default.");
        expect(!scene::edit_diagnostics_setting(settings, schema[i].key, std::nullopt), "Resetting a default must be a no-op.");
    }
    scene::edit_diagnostics_setting(settings, "event_capacity", "16384");
    scene::edit_diagnostics_setting(settings, "spike_threshold_ms", "73.5");
    scene::edit_diagnostics_setting(settings, "gpu_markers", "false");
    expect(scene::decode_diagnostics_settings(scene::encode_diagnostics_settings(settings)) == settings,
           "Diagnostics concrete values must round-trip through strict JSON.");
    auto const before_invalid = settings;
    for (auto const& invalid :
         {std::pair{"event_capacity", "999999999999"}, std::pair{"event_capacity", "262145"}, std::pair{"spike_threshold_ms", "nan"},
          std::pair{"spike_threshold_ms", "-1"}, std::pair{"gpu_markers", "maybe"}, std::pair{"missing", "1"}}) {
        expect_invalid([&] { scene::edit_diagnostics_setting(settings, invalid.first, invalid.second); },
                       "Diagnostics must reject unknown, malformed and oversized edits.");
        expect(settings == before_invalid, "Rejected diagnostics edits preserve the previous concrete snapshot.");
    }
    for (auto const invalid : {R"({"event_capacity":1})", R"({"event_capacity":1048577})", R"({"gpu_markers":"false"})",
                               R"({"spike_threshold_ms":null})", R"({"unknown":false})", "[]"}) {
        expect_invalid([&] { scene::decode_diagnostics_settings(invalid); }, "Diagnostics JSON rejects invalid types and bounds.");
    }
    scene::edit_diagnostics_setting(settings, "event_capacity", std::nullopt);
    scene::edit_diagnostics_setting(settings, "spike_threshold_ms", std::nullopt);
    scene::edit_diagnostics_setting(settings, "gpu_markers", std::nullopt);
    expect(settings == defaults, "Per-field diagnostics reset restores the concrete shipped values.");

    auto const project_path = root / "diagnostics" / assets::asset_id_string(assets::new_asset_id()) / "Diagnostics.tproject";
    scene::create_native_project(project_path, "Diagnostics");
    auto json = nlohmann::json::parse(read_text(project_path));
    expect(json.contains("diagnostics_settings") && json.at("diagnostics_settings").size() == schema.size(),
           "New native project files persist the complete diagnostics snapshot separately from rendering.");
    json.erase("diagnostics_settings");
    write_text(project_path, json.dump());
    expect(scene::NativeProject(project_path).descriptor().render_settings.diagnostics == defaults,
           "Existing projects without diagnostics settings migrate to shipped defaults.");
}

} // namespace

TEST(SettingsTypedScopes, Contracts) {
    tajs::test::TestDirectory   temp;
    const std::filesystem::path root(temp.path());
    std::filesystem::create_directories(root);
    check_editor(root);
    check_cache(root);
    check_render();
    check_render_pipeline_settings(root);
    check_project_schema(root);
    check_diagnostics(root);
}

TEST(SettingsTypedScopes, PrimaryVisibilityOwnsRasterTriangleSelection) {
    scene::RenderSettings settings;
    EXPECT_EQ(settings.primary_visibility, scene::PrimaryVisibility::Raster);
    EXPECT_TRUE(renderer::frame_options(settings).visibility_buffer());
    EXPECT_THROW(scene::edit_render_setting(settings, "opaque_shading", "forward_control"), std::invalid_argument);
    EXPECT_EQ(scene::encode_render_settings(settings).find("opaque_shading"), std::string::npos);

    ASSERT_TRUE(scene::edit_render_setting(settings, "primary_visibility", "software_ray"));
    auto restored = scene::decode_render_settings(scene::encode_render_settings(settings));
    EXPECT_EQ(restored, settings);
    EXPECT_FALSE(renderer::frame_options(restored).visibility_buffer());
    EXPECT_TRUE(renderer::frame_options(restored).software_primary());
    ASSERT_TRUE(scene::edit_render_setting(restored, "primary_visibility", std::nullopt));
    EXPECT_EQ(restored.primary_visibility, scene::PrimaryVisibility::Raster);
    EXPECT_TRUE(renderer::frame_options(restored).visibility_buffer());
    EXPECT_THROW(scene::decode_render_settings(R"({"primary_visibility":"visibility_buffer"})"), std::invalid_argument);
}

TEST(SettingsTypedScopes, PathReferenceSamplingPersistsAndRestoresInteractiveSampling) {
    scene::RenderSettings settings;
    settings.path_seed = 17;
    settings.path_continuous = false;
    settings.path_sample_limit = 5;
    settings.path_max_bounces = 2;
    settings.path_samples_per_frame = 2.F;
    ASSERT_TRUE(scene::edit_render_setting(settings, "path_wavefront", "false"));
    settings.path_denoise = true;
    settings.path_scale = .5F;
    settings.path_width = 160;
    settings.path_height = 90;
    settings.path_restart_at_target = true;
    ASSERT_TRUE(scene::edit_render_setting(settings, "reference_seed", "42"));
    ASSERT_TRUE(scene::edit_render_setting(settings, "reference_sample_limit", "27"));
    ASSERT_TRUE(scene::edit_render_setting(settings, "reference_max_bounces", "8"));
    ASSERT_TRUE(scene::edit_render_setting(settings, "reference_samples_per_frame", "4"));
    ASSERT_TRUE(scene::edit_render_setting(settings, "reference_continuous", "true"));
    ASSERT_TRUE(scene::edit_render_setting(settings, "reference_mesh_light_sampling", "true"));
    EXPECT_THROW(scene::edit_render_setting(settings, "reference_seed", "16777216"), std::invalid_argument);
    EXPECT_THROW(scene::edit_render_setting(settings, "reference_sample_limit", "0"), std::invalid_argument);
    EXPECT_THROW(scene::edit_render_setting(settings, "reference_max_bounces", "65"), std::invalid_argument);
    EXPECT_THROW(scene::edit_render_setting(settings, "reference_samples_per_frame", "0.5"), std::invalid_argument);
    auto const restored = scene::decode_render_settings(scene::encode_render_settings(settings));
    ASSERT_EQ(restored, settings);
    EXPECT_TRUE(renderer::ProjectRenderPlan(restored).inactive_reason("reference_sample_limit").empty());
    auto frame = renderer::frame_options(restored);
    renderer::select_frame_output(frame, renderer::Output::PathReference);
    EXPECT_TRUE(frame.path_wavefront);
    EXPECT_EQ(frame.reference_samples, 27U);
    EXPECT_EQ(frame.path_seed, 42U);
    EXPECT_EQ(frame.reference_bounces, 8U);
    EXPECT_EQ(frame.reference_samples_per_frame, 4.F);
    EXPECT_TRUE(frame.continuous_reference);
    EXPECT_TRUE(frame.mesh_light_sampling);
    EXPECT_FALSE(frame.reference_denoise);
    EXPECT_FALSE(frame.path_restart_at_target);
    EXPECT_EQ(frame.path_scale, 1.F);
    EXPECT_EQ(frame.path_width, 0U);
    EXPECT_EQ(frame.path_height, 0U);
    renderer::select_frame_output(frame, renderer::Output::Lighting);
    EXPECT_EQ(frame.reference_samples, 5U);
    EXPECT_EQ(frame.path_seed, 17U);
    EXPECT_EQ(frame.reference_bounces, 2U);
    EXPECT_EQ(frame.reference_samples_per_frame, 2.F);
    EXPECT_FALSE(frame.continuous_reference);
    EXPECT_FALSE(frame.mesh_light_sampling);
    EXPECT_TRUE(frame.reference_denoise);
    EXPECT_TRUE(frame.path_restart_at_target);
    EXPECT_FALSE(frame.path_wavefront);
    EXPECT_EQ(frame.path_scale, .5F);
    EXPECT_EQ(frame.path_width, 160U);
    EXPECT_EQ(frame.path_height, 90U);
    ASSERT_EQ(frame.intent, restored);
}

TEST(SettingsTypedScopes, RendererSwitchesOwnEnablement) {
    auto const schema = scene::render_setting_schema();
    for (auto const& setting : schema) {
        SCOPED_TRACE(setting.key);
        if (!setting.choice_labels.empty())
            EXPECT_EQ(setting.choice_labels.size(), std::get<core::SettingChoices>(setting.constraint).size());
        auto parent = setting.enable_key;
        for (size_t depth = 0; !parent.empty(); ++depth) {
            ASSERT_LT(depth, schema.size());
            auto const gate = std::ranges::find(schema, parent, &scene::RenderSettingDefinition::key);
            ASSERT_NE(gate, schema.end());
            EXPECT_TRUE(std::holds_alternative<bool>(gate->default_value));
            parent = gate->enable_key;
        }
    }
    for (auto key : {"shadow_method", "diffuse_indirect", "specular_indirect", "reconstruction_method"}) {
        SCOPED_TRACE(key);
        scene::RenderSettings settings;
        for (auto value : {"off", "none", "hybrid", "coordinated"})
            EXPECT_THROW(scene::edit_render_setting(settings, key, value), std::invalid_argument);
        EXPECT_EQ(settings, scene::RenderSettings{});
    }
    EXPECT_THROW(scene::decode_render_settings(R"({"hybrid_shadow_distance_m":12})"), std::invalid_argument);
}

TEST(SettingsTypedScopes, DisabledMethodsSurviveReloadAndIndependentReactivation) {
    scene::RenderSettings settings;
    for (auto [key, value] : {std::pair{"specular_indirect", "ray_traced"},
                              {"diffuse_indirect", "probes"},
                              {"specular_indirect_enabled", "false"},
                              {"diffuse_indirect_enabled", "false"},
                              {"shadows_enabled", "false"}})
        ASSERT_TRUE(scene::edit_render_setting(settings, key, value)) << key;
    auto restored = scene::decode_render_settings(scene::encode_render_settings(settings));
    ASSERT_EQ(restored, settings);
    for (auto key : {"specular_indirect_enabled", "diffuse_indirect_enabled", "shadows_enabled"}) {
        SCOPED_TRACE(key);
        auto active = restored;
        ASSERT_TRUE(scene::edit_render_setting(active, key, "true"));
        auto const request = renderer::frame_options(active);
        EXPECT_EQ(request.specular_indirect,
                  active.specular_indirect_enabled ? scene::SpecularIndirect::RayTraced : scene::SpecularIndirect::Off);
        EXPECT_EQ(request.diffuse_indirect, active.diffuse_indirect_enabled ? scene::DiffuseIndirect::Probes : scene::DiffuseIndirect::Off);
        EXPECT_EQ(request.technique != renderer::Technique::Off, active.shadows_enabled);
        EXPECT_TRUE(request.direct_diffuse && request.direct_specular);
        EXPECT_EQ(scene::decode_render_settings(scene::encode_render_settings(active)), active);
    }
}

TEST(SettingsTypedScopes, ShadowFiltersSurviveSourceChangesAndDisabledReload) {
    for (auto [key, expected] : {std::pair{"hard", scene::ShadowMethod::Hard},
                                 {"filtered", scene::ShadowMethod::Filtered},
                                 {"contact_hardening", scene::ShadowMethod::ContactHardening}}) {
        SCOPED_TRACE(key);
        scene::RenderSettings settings;
        scene::edit_render_setting(settings, "shadow_filter", key);
        auto const check = [&](scene::ShadowMethod method, bool filter_active) {
            auto const restored = scene::decode_render_settings(scene::encode_render_settings(settings));
            ASSERT_EQ(restored, settings);
            EXPECT_EQ(restored.shadow_filter, scene::shadow_filter_for(expected));
            EXPECT_EQ(renderer::frame_options(restored).technique, method);
            EXPECT_EQ(renderer::ProjectRenderPlan(restored).inactive_reason("shadow_filter").empty(), filter_active);
        };
        check(expected, true);
        ASSERT_TRUE(scene::edit_render_setting(settings, "shadow_method", "ray_traced"));
        check(scene::ShadowMethod::RayTraced, false);
        ASSERT_TRUE(scene::edit_render_setting(settings, "shadows_enabled", "false"));
        check(scene::ShadowMethod::Off, false);
        ASSERT_TRUE(scene::edit_render_setting(settings, "shadow_method", "shadow_maps"));
        check(scene::ShadowMethod::Off, false);
        ASSERT_TRUE(scene::edit_render_setting(settings, "shadows_enabled", "true"));
        check(expected, true);
    }
}

TEST(SettingsTypedScopes, LightingContributionEligibility) {
    auto settings =
        scene::decode_render_settings(R"({"specular_indirect_enabled":false,"shadow_method":"ray_traced","ao_method":"ray_traced"})");
    auto const active = [&](std::string_view key) { return tajs::renderer::ProjectRenderPlan(settings).inactive_reason(key).empty(); };
    EXPECT_FALSE(active("reflection_range_m"));
    EXPECT_TRUE(tajs::renderer::ProjectRenderPlan(settings).publication.ray_scene);
    settings.environment_lighting = false;
    EXPECT_TRUE(settings.visible_background);
    EXPECT_FALSE(active("ao_enabled"));
    settings.direct_diffuse = false;
    settings.direct_specular = false;
    EXPECT_TRUE(active("shadow_method"));
    EXPECT_TRUE(tajs::renderer::ProjectRenderPlan(settings).publication.ray_scene);
    settings.transmission = false;
    EXPECT_FALSE(active("shadow_method"));
    EXPECT_FALSE(tajs::renderer::ProjectRenderPlan(settings).publication.ray_scene);
    settings.direct_specular = true;
    EXPECT_TRUE(active("shadow_method"));
    settings.lighting_transport = scene::LightingTransport::Path;
    for (auto key : {"shadow_method", "specular_indirect", "diffuse_indirect"})
        EXPECT_FALSE(active(key));
    EXPECT_TRUE(tajs::renderer::ProjectRenderPlan(settings).inactive_reason("specular_indirect").starts_with("Enable "));
    settings.specular_indirect_enabled = true;
    EXPECT_TRUE(tajs::renderer::ProjectRenderPlan(settings).inactive_reason("specular_indirect").starts_with("Path transport"));
    settings.specular_indirect_enabled = false;
    for (auto key :
         {"shadows_enabled", "specular_indirect_enabled", "diffuse_indirect_enabled", "visible_background", "environment_lighting",
          "surface_emission", "direct_diffuse", "direct_specular", "transmission", "participating_media"}) {
        SCOPED_TRACE(key);
        EXPECT_TRUE(active(key));
    }
    EXPECT_FALSE(active("shadow_filter_scale"));
    EXPECT_FALSE(active("reflection_range_m"));
    settings.participating_media = false;
    EXPECT_FALSE(active("spectral_absorption"));
}

TEST(SettingsTypedScopes, EditorDistanceRoundTrip) {
    using namespace tajs::editor;
    EXPECT_EQ(format_display_distance(.25F, DistanceUnit::Meters), L"0.25");
    EXPECT_EQ(format_display_distance(.25F, DistanceUnit::Centimeters), L"25");
    EXPECT_EQ(format_display_distance(-.25F, DistanceUnit::Millimeters), L"-250");
    EXPECT_EQ(parse_display_distance(L"  -25  ", DistanceUnit::Centimeters), -.25F);
    EXPECT_THROW(static_cast<void>(parse_display_distance(L"25 cm", DistanceUnit::Centimeters)), std::invalid_argument);
    for (auto unit : {DistanceUnit::Meters, DistanceUnit::Centimeters, DistanceUnit::Millimeters}) {
        for (auto meters : {-.123456789F, .00000001234567F, std::numeric_limits<float>::denorm_min(), std::numeric_limits<float>::max()}) {
            EXPECT_EQ(parse_display_distance(format_display_distance(meters, unit), unit), meters);
        }
    }
}

TEST(SettingsTypedScopes, EditorStreamingAllocationLimitRoundTrip) {
    using namespace tajs;
    test::TestDirectory temp;
    auto const          path = std::filesystem::path(temp.path()) / "editor.ini";
    std::ofstream(path) << "frame_limit=120\n";
    auto preferences = editor::load_editor_preferences(path);
    EXPECT_EQ(preferences.streaming_allocation_limit_bytes(), std::numeric_limits<std::uint64_t>::max());

    auto const schema = editor::editor_setting_schema();
    auto const limit = std::ranges::find(schema, "streaming_allocation_limit_mib", &editor::EditorSetting::key);
    ASSERT_NE(limit, schema.end());
    EXPECT_EQ(limit->unit, "MiB");
    EXPECT_EQ(limit->scopes, static_cast<core::SettingScopeMask>(core::SettingScope::Editor));
    EXPECT_FALSE(limit->presentation_key.empty());
    editor::edit_editor_setting(preferences, *limit, "768");
    EXPECT_THROW(editor::edit_editor_setting(preferences, *limit, "-1"), std::invalid_argument);
    editor::save_editor_preferences(path, preferences);
    auto reopened = editor::load_editor_preferences(path);
    EXPECT_EQ(reopened.streaming_allocation_limit_mib, 768U);
    EXPECT_EQ(reopened.streaming_allocation_limit_bytes(), 805306368ULL);
    EXPECT_EQ(reopened.frame_limit, 120U);

    editor::edit_editor_setting(reopened, *limit, std::nullopt);
    editor::save_editor_preferences(path, reopened);
    EXPECT_EQ(editor::load_editor_preferences(path).streaming_allocation_limit_bytes(), std::numeric_limits<std::uint64_t>::max());
}

TEST(SettingsTypedScopes, EditorGpuMemoryBudgetRoundTrip) {
    using namespace tajs;
    test::TestDirectory temp;
    auto const          path = std::filesystem::path(temp.path()) / "editor.ini";
    std::ofstream(path) << "streaming_allocation_limit_mib=768\n";
    auto       preferences = editor::load_editor_preferences(path);
    auto const default_policy = preferences.residency_policy();
    EXPECT_EQ(default_policy.backing_limit_bytes, std::numeric_limits<std::uint64_t>::max());
    for (auto const& budget : default_policy.budgets) {
        EXPECT_EQ(budget.soft_bytes, 0U);
        EXPECT_EQ(budget.hard_bytes, std::numeric_limits<std::uint64_t>::max());
        EXPECT_EQ(budget.priority, 0U);
    }
    auto const schema = editor::editor_setting_schema();
    auto const apply = [&](std::string_view key, std::string_view value, std::string_view unit) {
        SCOPED_TRACE(key);
        auto const setting = std::ranges::find(schema, key, &editor::EditorSetting::key);
        ASSERT_NE(setting, schema.end());
        EXPECT_EQ(setting->unit, unit);
        EXPECT_EQ(setting->scopes, static_cast<core::SettingScopeMask>(core::SettingScope::Editor));
        EXPECT_FALSE(setting->presentation_key.empty());
        EXPECT_EQ(setting->get(preferences), core::SettingValue{0U});
        EXPECT_THROW(editor::edit_editor_setting(preferences, *setting, "-1"), std::invalid_argument);
        editor::edit_editor_setting(preferences, *setting, value);
    };

    apply("gpu_memory_backing_limit_mib", "4096", "MiB");
    apply("gpu_memory.materials.soft_target_mib", "512", "MiB");
    apply("gpu_memory.materials.hard_ceiling_mib", "1024", "MiB");
    apply("gpu_memory.materials.priority", "9", "");
    apply("gpu_memory.mesh_pages.soft_target_mib", "128", "MiB");
    apply("gpu_memory.mesh_pages.hard_ceiling_mib", "256", "MiB");
    apply("gpu_memory.mesh_pages.priority", "3", "");
    editor::save_editor_preferences(path, preferences);
    auto const reopened = editor::load_editor_preferences(path);
    EXPECT_EQ(reopened, preferences);
    EXPECT_EQ(reopened.streaming_allocation_limit_mib, 768U);
    auto const policy = reopened.residency_policy();
    EXPECT_EQ(policy.backing_limit_bytes, 4'294'967'296ULL);
    auto const& materials = policy.budgets[static_cast<std::size_t>(graphics::MemorySubsystem::Materials)];
    EXPECT_EQ(materials.soft_bytes, 536'870'912ULL);
    EXPECT_EQ(materials.hard_bytes, 1'073'741'824ULL);
    EXPECT_EQ(materials.priority, 9U);
    auto const& mesh_pages = policy.budgets[static_cast<std::size_t>(graphics::MemorySubsystem::MeshPages)];
    EXPECT_EQ(mesh_pages.soft_bytes, 134'217'728ULL);
    EXPECT_EQ(mesh_pages.hard_bytes, 268'435'456ULL);
    EXPECT_EQ(mesh_pages.priority, 3U);

    auto const subsystem_fields = std::ranges::count_if(schema, [](auto const& setting) { return setting.key.starts_with("gpu_memory."); });
    EXPECT_EQ(subsystem_fields, 3 * static_cast<std::ptrdiff_t>(graphics::MemorySubsystem::Count));

    auto const mesh_ceiling = std::ranges::find(schema, "gpu_memory.mesh_pages.hard_ceiling_mib", &editor::EditorSetting::key);
    ASSERT_NE(mesh_ceiling, schema.end());
    preferences = reopened;
    editor::edit_editor_setting(preferences, *mesh_ceiling, std::nullopt);
    auto const  reset = preferences.residency_policy();
    auto const& reset_mesh_pages = reset.budgets[static_cast<std::size_t>(graphics::MemorySubsystem::MeshPages)];
    EXPECT_EQ(reset_mesh_pages.hard_bytes, std::numeric_limits<std::uint64_t>::max());
    EXPECT_EQ(reset_mesh_pages.soft_bytes, mesh_pages.soft_bytes);
    EXPECT_EQ(reset_mesh_pages.priority, mesh_pages.priority);
}

TEST(SettingsTypedScopes, EditorAppearanceRoundTripValidationAndReset) {
    using namespace tajs;
    test::TestDirectory temp;
    auto const          path = std::filesystem::path(temp.path()) / "appearance.ini";
    auto const          schema = editor::editor_setting_schema();
    auto const          find_setting = [&](std::string_view key) -> editor::EditorSetting const& {
        auto const it = std::ranges::find(schema, key, &editor::EditorSetting::key);
        expect(it != schema.end(), "Appearance setting must be in editor schema.");
        return *it;
    };

    editor::EditorPreferences prefs;
    prefs.frame_limit = 90U;
    prefs.workspace.left_dock_width = 277;

    // Every choice setting in editor_setting_schema must provide matching human-readable labels.
    for (auto const& setting : schema) {
        if (auto const* choices = std::get_if<core::SettingChoices>(&setting.constraint)) {
            EXPECT_EQ(setting.choice_labels.size(), choices->size()) << setting.key;
        }
    }

    // UTF-8 family name with #, ;, quotes, and Polish characters must round-trip losslessly.
    std::string const tricky_family = "Trial #1; \"Żółć\" Sans  ";
    editor::edit_editor_setting(prefs, find_setting("ui_family"), tricky_family);
    editor::edit_editor_setting(prefs, find_setting("ui_code_family"), "Cascadia Code #2");
    editor::edit_editor_setting(prefs, find_setting("ui_text_scale"), "96");
    editor::edit_editor_setting(prefs, find_setting("ui_density"), "compact");
    editor::edit_editor_setting(prefs, find_setting("ui_control_weight"), "375");
    editor::edit_editor_setting(prefs, find_setting("ui_heading_weight"), "650");
    editor::edit_editor_setting(prefs, find_setting("ui_width"), "97");
    editor::edit_editor_setting(prefs, find_setting("ui_optical_mode"), "fixed");
    editor::edit_editor_setting(prefs, find_setting("ui_optical_points"), "11.25");

    // Reject invalid values per field while preserving authored values.
    EXPECT_THROW(editor::edit_editor_setting(prefs, find_setting("ui_width"), "narrow"), std::invalid_argument);
    EXPECT_THROW(editor::edit_editor_setting(prefs, find_setting("ui_width"), "10"), std::invalid_argument);
    EXPECT_THROW(editor::edit_editor_setting(prefs, find_setting("ui_text_scale"), "30"), std::invalid_argument);
    EXPECT_THROW(editor::edit_editor_setting(prefs, find_setting("ui_control_weight"), "950"), std::invalid_argument);
    EXPECT_THROW(editor::edit_editor_setting(prefs, find_setting("ui_density"), "tiny"), std::invalid_argument);
    EXPECT_THROW(editor::edit_editor_setting(prefs, find_setting("ui_optical_mode"), "magic"), std::invalid_argument);
    EXPECT_THROW(editor::edit_editor_setting(prefs, find_setting("ui_family"), std::string("Bad\nFont")), std::invalid_argument);

    editor::save_editor_preferences(path, prefs);
    auto const reopened = editor::load_editor_preferences(path);
    EXPECT_EQ(reopened, prefs);
    EXPECT_EQ(reopened.ui_family, tricky_family);
    EXPECT_EQ(reopened.ui_code_family, "Cascadia Code #2");
    EXPECT_FLOAT_EQ(reopened.ui_text_scale, 96.F);
    EXPECT_EQ(reopened.ui_density, ui::Density::Compact);
    EXPECT_EQ(reopened.ui_control_weight, 375U);
    EXPECT_EQ(reopened.ui_heading_weight, 650U);
    EXPECT_EQ(reopened.ui_width, "97");
    EXPECT_EQ(reopened.ui_optical_mode, ui::OpticalMode::Fixed);
    EXPECT_FLOAT_EQ(reopened.ui_optical_points, 11.25F);

    // Temporarily unavailable family is retained in profile and resolves to fallback without error.
    auto const profile = reopened.typography_profile();
    auto const resolved = ui::resolve_text_style(ui::TextRole::Control, profile);
    EXPECT_TRUE(resolved->used_fallback_family);
    EXPECT_FALSE(resolved->effective_family.empty());

    // Malformed per-field lines on disk are rejected individually without corrupting valid siblings.
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        out << "ui_width=not_a_number\nui_text_scale=999\nui_family=\"unterminated\n";
    }
    auto const tolerant = editor::load_editor_preferences(path);
    EXPECT_EQ(tolerant.ui_family, tricky_family);
    EXPECT_EQ(tolerant.ui_width, "97");
    EXPECT_FLOAT_EQ(tolerant.ui_text_scale, 96.F);

    // Reset Appearance restores appearance defaults without touching general settings or docking layout.
    prefs.reset_appearance();
    EXPECT_TRUE(prefs.appearance_is_default());
    EXPECT_EQ(prefs.ui_width, "default");
    EXPECT_EQ(prefs.frame_limit, 90U);
    EXPECT_EQ(prefs.workspace.left_dock_width, 277);
}
