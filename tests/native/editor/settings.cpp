#include "tests/support/environment.h"
#include "editor/render_preferences.h"
#include "editor/workspace_layout.h"
#include "engine/assets/derived_data_preferences.h"
#include "engine/project/native_project.h"
#include "engine/scene/render_settings.h"
#include "engine/scene/document.h"
#include "engine/renderer/frame/frame_options.h"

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

    scene::edit_render_setting(settings, "ao_method", "ray_traced");
    scene::edit_render_setting(settings, "ao_enabled", "false");
    expect(!settings.ao_enabled && settings.ao_method == scene::AmbientOcclusionMethod::RayTraced,
           "Disabling an effect must retain its selected method.");
    scene::edit_render_setting(settings, "lighting_transport", "path");
    scene::edit_render_setting(settings, "primary_visibility", "software_ray");
    scene::edit_render_setting(settings, "path_sample_limit", "20000");
    scene::edit_render_setting(settings, "path_max_bounces", "24");
    scene::edit_render_setting(settings, "path_samples_per_frame", "0.25");
    scene::edit_render_setting(settings, "path_denoise", "true");
    scene::edit_render_setting(settings, "path_continuous", "true");
    scene::edit_render_setting(settings, "probe_updates_per_frame", "17");
    auto const reopened = scene::decode_render_settings(scene::encode_render_settings(settings));
    expect(reopened == settings, "Concrete path, retained method and scheduling values must round-trip exactly.");
    auto const frame = renderer::frame_options(reopened);
    expect(frame.path_transport && frame.software_primary && frame.reference_samples == 20000 && frame.reference_bounces == 24 &&
               frame.reference_samples_per_frame == 0.25F && frame.reference_denoise && frame.continuous_reference &&
               frame.probe_updates_per_frame == 17,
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

std::string read_text(std::filesystem::path const& path) {
    std::ifstream input(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
}

void write_text(std::filesystem::path const& path, std::string const& text) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output << text;
    output.close();
    expect(static_cast<bool>(output), "Could not publish a settings fixture.");
}

void check_render_pipeline_settings(std::filesystem::path const& root) {
    scene::ProjectRenderSettings settings{
        .values = scene::decode_render_settings(
            R"({"primary_visibility":"visibility_buffer","gpu_occlusion_culling":true,"reconstruction_method":"fsr","fsr_quality":"balanced","fsr_fallback":"taa","fsr_sharpness":0.75,"frame_generation":true,"descriptor_binding":"bounded"})")};
    auto const frame = renderer::frame_options(settings.values);
    expect(frame.visibility_buffer && frame.gpu_occlusion_culling && frame.fsr_quality == 3U && frame.fsr_sharpness == 0.75F &&
               frame.temporal_antialiasing && frame.frame_generation,
           "Concrete visibility and reconstruction methods must reach the renderer, including the selected FSR fallback.");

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
               json.at("render_settings").at("shadow_method") == "hard" && json.at("render_settings").at("ao_enabled") == true,
           "Saving concrete values includes values equal to shipped defaults, preventing default changes from changing saved projects.");

    constexpr std::array invalid_values{
        std::pair{"fsr_quality", "6"},
        std::pair{"fsr_quality", "off"},
        std::pair{"fsr_fallback", "fsr"},
        std::pair{"descriptor_binding", "bindless"},
        std::pair{"fsr_sharpness", "-0.01"},
        std::pair{"fsr_sharpness", "1.01"},
        std::pair{"fsr_sharpness", "nan"},
        std::pair{"fsr_sharpness", "inf"},
        std::pair{"path_max_bounces", "200"},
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
         {R"({"fsr_quality":3})", R"({"ao_enabled":1})", R"({"primary_visibility":"mesh_shader"})", R"({"path_max_bounces":1.5})",
          R"({"fsr_sharpness":1.01})", R"({"future_unknown":false})", R"({"path_sample_limit":4294967296})",
          R"({"path_samples_per_frame":1e100})", R"({"path_samples_per_frame":"0.25"})", R"({"path_samples_per_frame":0})"}) {
        expect_invalid([&] { static_cast<void>(scene::decode_render_settings(invalid)); },
                       "Native settings must reject incompatible types, unknown keys and unsupported methods.");
    }
    expect(scene::decode_render_settings(R"({"path_samples_per_frame":16})").path_samples_per_frame == 16.F,
           "Current-schema projects written before fractional rates must keep their integer cadence.");
}

void check_legacy_migration(std::filesystem::path const& root) {
    auto const empty = scene::migrate_legacy_render_settings("{}", "{}", "");
    expect(empty.primary_visibility == scene::PrimaryVisibility::Raster &&
               empty.lighting_transport == scene::LightingTransport::Composable && empty.shadow_method == scene::ShadowMethod::Hard &&
               empty.ao_enabled && empty.ao_radius == 1.15F && empty.ao_intensity == 2.4F && empty.path_sample_limit == 32 &&
               empty.path_max_bounces == 3 && empty.path_samples_per_frame == 1 && !empty.path_continuous && !empty.path_denoise &&
               empty.reconstruction_method == scene::ReconstructionMethod::None,
           "Schema-one migration must retain the original fixed rendering defaults.");
    constexpr std::string_view defaults =
        R"({"software_primary":true,"visibility_buffer":true,"shadow_technique":2,"ambient_occlusion":true,"ray_ambient_occlusion":true,"screen_reflections":true,"hybrid_reflections":true,"diffuse_probes":true,"fsr_quality":3,"temporal_antialiasing":true,"reference_samples":64,"reference_bounces":7,"reference_samples_per_frame":4,"continuous_reference":true,"reference_denoise":true,"path_transport":true,"exposure_ev":2})";
    constexpr std::string_view profiles =
        R"({"Unused":{"ao_radius_m":0.25},"Selected":{"software_primary":false,"ambient_occlusion":false,"screen_reflections":false,"fsr_quality":0,"continuous_reference":false,"exposure_ev":0}})";
    auto const migrated = scene::migrate_legacy_render_settings(defaults, profiles, "Selected");
    expect(migrated.primary_visibility == scene::PrimaryVisibility::VisibilityBuffer && !migrated.ao_enabled &&
               migrated.ao_method == scene::AmbientOcclusionMethod::RayTraced && !migrated.reflections_enabled &&
               migrated.reflection_method == scene::ReflectionMethod::ScreenSpaceWithRayFallback && migrated.exposure_ev == 0 &&
               !migrated.path_continuous && migrated.path_sample_limit == 64 && migrated.path_max_bounces == 7 &&
               migrated.path_samples_per_frame == 4 && migrated.path_denoise &&
               migrated.diffuse_indirect == scene::DiffuseIndirect::Probes &&
               migrated.reconstruction_method == scene::ReconstructionMethod::TemporalAA,
           "An active legacy profile must flatten false/zero values while retaining unmodified transport and disabled-effect selections.");
    auto const base = scene::migrate_legacy_render_settings(defaults, profiles, "");
    expect(base.primary_visibility == scene::PrimaryVisibility::SoftwareRay &&
               base.reconstruction_method == scene::ReconstructionMethod::Fsr && base.fsr_quality == scene::FsrQuality::Balanced &&
               base.fsr_fallback == scene::FsrFallback::TemporalAA,
           "Legacy precedence must retain software primary and the TAA fallback of an FSR request.");
    auto const base_frame = renderer::frame_options(base);
    expect(base_frame.software_primary && !base_frame.visibility_buffer && base_frame.fsr_quality == 3 && base_frame.temporal_antialiasing,
           "Migrated typed values must retain the old runtime primary and FSR-fallback choices.");
    expect_invalid([&] { scene::migrate_legacy_render_settings(defaults, profiles, "Missing"); }, "Missing legacy profiles must fail.");
    expect_invalid([&] { scene::migrate_legacy_render_settings("{}", R"({"Unused":{"unknown":false}})", ""); },
                   "Unknown keys in unused legacy profiles must not be silently discarded.");
    expect_invalid([&] { scene::migrate_legacy_render_settings(R"({"fsr_quality":6})", "{}", ""); },
                   "Invalid legacy enum indices must fail before conversion.");
    expect_invalid([&] { scene::migrate_legacy_render_settings("{}", R"({" bad ":{}})", ""); },
                   "Legacy profile names retain their validation contract.");

    auto const path = root / "migration" / assets::asset_id_string(assets::new_asset_id()) / "Migration.tproject";
    scene::create_native_project(path, "Legacy migration");
    scene::NativeProject const created(path);
    auto const                 level_path = created.startup_scene();
    auto const                 level_before = read_text(level_path);
    auto                       old = nlohmann::json::parse(read_text(path));
    old["schema_version"] = 1;
    old["startup_level"] = old.at("startup_scene");
    old.erase("startup_scene");
    old.erase("render_settings");
    old["render_defaults"] = nlohmann::json::parse(defaults);
    old["quality_profiles"] = nlohmann::json::parse(profiles);
    old["quality_profile"] = "Selected";
    auto const old_bytes = old.dump(2) + "\n";
    write_text(path, old_bytes);
    EXPECT_THROW(static_cast<void>(scene::NativeProject(path)), std::exception);
    static_cast<void>(scene::upgrade_scenes(path, false));
    expect(read_text(path) == old_bytes && read_text(level_path) == level_before, "Preview must not modify the project.");
    static_cast<void>(scene::upgrade_scenes(path, true));
    expect(scene::open_scene(level_path).render_settings == migrated, "The explicit upgrade must flatten render settings.");
    auto const saved = nlohmann::json::parse(read_text(path));
    expect(saved.at("schema_version") == 4 && !saved.contains("render_defaults") && !saved.contains("quality_profiles") &&
               !saved.contains("quality_profile") && scene::NativeProject(path).descriptor().render_settings.values == migrated &&
               scene::NativeProject(path).read_scene(level_path).id == created.descriptor().startup_scene,
           "An explicit upgrade must migrate to one complete concrete snapshot without changing effective rendering or Level content.");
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
    check_legacy_migration(root);
    check_diagnostics(root);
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
