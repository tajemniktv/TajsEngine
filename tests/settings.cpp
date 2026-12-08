#include "editor/render_preferences.h"
#include "engine/assets/derived_data_preferences.h"
#include "engine/project/native_project.h"
#include "engine/scene/render_settings.h"
#include "engine/scene/native_level.h"
#include "engine/renderer/frame/frame_options.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <fstream>
#include <iostream>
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
        << "\xEF\xBB\xBFgpu_timings=0\nrealtime_viewport=0\nvsync=false\nframe_limit=120\n"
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
    editor::save_editor_preferences(path, preferences);
    const auto reopened = editor::load_editor_preferences(path);
    expect(reopened.frame_limit == 0 && reopened.workspace == preferences.workspace,
           "Reset should persist the default without changing layout.");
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
    const auto& schema = scene::render_setting_schema();
    const auto  accepts = [](const auto& definition, core::SettingScope scope) {
        return (definition.scopes & static_cast<core::SettingScopeMask>(scope)) != 0U;
    };
    expect(std::ranges::none_of(schema, [&](const auto& definition) { return accepts(definition, core::SettingScope::Level); }),
           "Render settings must have no Level scope.");
    const auto bounces = std::ranges::find(schema, "reference_bounces", &scene::RenderSettingDefinition::key);
    expect(bounces != schema.end() && accepts(*bounces, core::SettingScope::Session),
           "The Path Reference bounce limit should permit per-capture overrides.");
    scene::RenderSettingsLayer settings;
    expect(scene::edit_render_setting(settings, "ao_radius_m", "125 cm") && settings.values.ao_radius == 1.25f,
           "Render settings should convert supported distance input before validation.");
    expect_invalid([&] { scene::edit_render_setting(settings, "ao_radius_m", "11 m"); },
                   "Converted render distances must respect the schema range.");
    expect(settings.values.ao_radius == 1.25f, "Rejected render input must preserve the authored value.");
    expect(scene::edit_render_setting(settings, "ao_radius_m", std::nullopt) && settings.fields.none() &&
               settings.values.ao_radius == scene::RenderSettings{}.ao_radius,
           "Reset must remove the authored value and restore its default storage value.");

    expect(!scene::RenderSettings{}.continuous_reference && !scene::decode_render_settings("{}").values.continuous_reference,
           "New and existing projects without an explicit continuous setting must use a finite path sample limit.");
    scene::edit_render_setting(settings, "path_transport", "true");
    scene::edit_render_setting(settings, "software_primary", "true");
    scene::edit_render_setting(settings, "reference_samples", "5");
    scene::edit_render_setting(settings, "reference_samples_per_frame", "2");
    scene::edit_render_setting(settings, "reference_denoise", "true");
    scene::edit_render_setting(settings, "continuous_reference", "true");
    scene::edit_render_setting(settings, "probe_updates_per_frame", "17");
    auto const reopened = scene::decode_render_settings(scene::encode_render_settings(settings));
    expect(reopened == settings, "Path modes, sampling, denoising and bounded probe updates must round-trip their authored fields.");
    auto const frame = renderer::frame_options(reopened.values);
    expect(frame.path_transport && frame.software_primary && frame.reference_samples == 5 && frame.reference_samples_per_frame == 2 &&
               frame.reference_denoise && frame.continuous_reference && frame.probe_updates_per_frame == 17,
           "The effective renderer must receive the authored path and probe controls.");

    scene::ProjectRenderSettings project;
    project.defaults = reopened;
    project.selected_profile = "Finite";
    auto& profile = project.profiles[project.selected_profile];
    scene::edit_render_setting(profile, "continuous_reference", "false");
    expect(!scene::resolve_render_settings(project).values.continuous_reference,
           "A quality profile must be able to cap continuous project path accumulation.");
    scene::edit_render_setting(profile, "continuous_reference", std::nullopt);
    expect(scene::resolve_render_settings(project).values.continuous_reference,
           "Resetting the profile's continuous setting must restore project inheritance.");
}

void check_render_pipeline_settings(std::filesystem::path const& root) {
    using Group = scene::RenderSettingGroup;
    using Scope = scene::RenderSettingScope;
    constexpr std::array fields{
        std::pair{"visibility_buffer", Group::Geometry}, std::pair{"gpu_occlusion_culling", Group::Geometry},
        std::pair{"fsr_quality", Group::Reconstruction}, std::pair{"fsr_sharpness", Group::Reconstruction},
        std::pair{"frame_generation", Group::Display},
    };
    auto const& schema = scene::render_setting_schema();
    auto const  check_scopes = [&](scene::EffectiveRenderSettings const& effective, Scope scope) {
        for (auto const& [key, group] : fields) {
            auto const field = std::ranges::find(schema, key, &scene::RenderSettingDefinition::key);
            expect(field != schema.end() && field->group == group,
                   "Pipeline settings must be discoverable in their Project Settings categories.");
            auto const authored_scopes = core::SettingScope::Project | core::SettingScope::QualityProfile;
            expect((field->scopes & authored_scopes) == authored_scopes,
                   "Pipeline settings must support both project defaults and quality profiles.");
            expect(effective.scopes[static_cast<std::size_t>(field - schema.begin())] == scope,
                   "Effective pipeline settings must report the layer that supplies their value.");
        }
    };

    scene::ProjectRenderSettings settings;
    settings.defaults = scene::decode_render_settings(
        R"({"visibility_buffer":true,"gpu_occlusion_culling":true,"fsr_quality":3,"fsr_sharpness":0.75,"frame_generation":true})");
    auto const project_values = settings.defaults.values;
    expect(settings.defaults.fields.count() == fields.size() &&
               scene::decode_render_settings(scene::encode_render_settings(settings.defaults)) == settings.defaults,
           "Visibility, culling, upscaling and frame generation must retain all explicitly authored fields through serialization.");
    auto const frame = renderer::frame_options(scene::resolve_render_settings(settings).values);
    expect(frame.visibility_buffer && frame.gpu_occlusion_culling && frame.fsr_quality == 3U && frame.fsr_sharpness == 0.75F &&
               frame.frame_generation,
           "The renderer must receive nondefault project visibility and reconstruction controls without dropping a field.");
    check_scopes(scene::resolve_render_settings(settings), Scope::Project);

    settings.selected_profile = "Native";
    auto& profile = settings.profiles[settings.selected_profile];
    profile = scene::decode_render_settings(
        R"({"visibility_buffer":false,"gpu_occlusion_culling":false,"fsr_quality":0,"fsr_sharpness":0.25,"frame_generation":false})");
    auto const profile_values = profile.values;
    scene::validate_project_render_settings(settings);
    check_scopes(scene::resolve_render_settings(settings), Scope::QualityProfile);

    auto const path = root / "pipeline" / assets::asset_id_string(assets::new_asset_id()) / "Pipeline.tproject";
    scene::create_native_project(path, "Pipeline settings");
    scene::NativeProject project(path);
    auto const           write = project.settings_write(settings);
    project.write({}, std::span(&write, 1U));
    scene::NativeProject const reopened(path);
    expect(reopened.descriptor().render_settings == settings,
           "A saved project must preserve pipeline defaults, explicit disabled profile values and the selected profile.");
    auto const opened = scene::open_level(path);
    auto const profile_frame = renderer::frame_options(opened.render_settings);
    expect(!profile_frame.visibility_buffer && !profile_frame.gpu_occlusion_culling && profile_frame.fsr_quality == 0U &&
               profile_frame.fsr_sharpness == 0.25F && !profile_frame.frame_generation,
           "Opening a project's startup Level must apply explicit false and zero profile values over enabled project defaults.");

    for (auto const& [key, group] : fields) {
        static_cast<void>(group);
        expect(scene::edit_render_setting(profile, key, std::nullopt), "Reset must remove each explicitly authored profile field.");
    }
    expect(profile.fields.none() && scene::resolve_render_settings(settings).values == project_values,
           "Resetting every pipeline profile field must restore project inheritance without losing the profile itself.");
    check_scopes(scene::resolve_render_settings(settings), Scope::Project);

    profile = settings.defaults;
    settings.defaults.values = profile_values;
    expect(scene::resolve_render_settings(settings).values == project_values,
           "Explicit overrides equal to inherited values must stay pinned when project defaults change later.");
    for (auto const& [key, group] : fields) {
        static_cast<void>(group);
        scene::edit_render_setting(profile, key, std::nullopt);
        scene::edit_render_setting(settings.defaults, key, std::nullopt);
    }
    expect(settings.defaults.fields.none() && scene::resolve_render_settings(settings).values == scene::RenderSettings{} &&
               scene::decode_render_settings("{}").values == scene::RenderSettings{},
           "An unconfigured or fully reset project must retain engine defaults instead of enabling new rendering features implicitly.");
    check_scopes(scene::resolve_render_settings(settings), Scope::EngineDefault);

    constexpr std::array invalid_values{
        std::pair{"fsr_quality", "6"},       std::pair{"fsr_quality", "-1"},     std::pair{"fsr_quality", "1.5"},
        std::pair{"fsr_sharpness", "-0.01"}, std::pair{"fsr_sharpness", "1.01"}, std::pair{"fsr_sharpness", "nan"},
        std::pair{"fsr_sharpness", "inf"},
    };
    profile = scene::decode_render_settings(R"({"fsr_quality":5,"fsr_sharpness":1})");
    auto const before = profile;
    for (auto const& [key, value] : invalid_values) {
        expect_invalid([&] { scene::edit_render_setting(profile, key, value); },
                       "Invalid FSR modes and nonfinite or out-of-range sharpness must be rejected before editing a profile.");
        expect(profile == before && profile.values == before.values, "Rejected pipeline edits must preserve values and override bits.");
    }
    expect_invalid([&] { static_cast<void>(scene::decode_render_settings(R"({"fsr_quality":6})")); },
                   "Project loading must reject an unsupported FSR mode even when it bypasses interactive editing.");
    expect_invalid([&] { static_cast<void>(scene::decode_render_settings(R"({"fsr_sharpness":1.01})")); },
                   "Project loading must enforce the same sharpness bounds as interactive editing.");
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        expect(argc == 2, "Pass the settings test directory.");
        const std::filesystem::path root(argv[1]);
        std::filesystem::create_directories(root);
        check_editor(root);
        check_cache(root);
        check_render();
        check_render_pipeline_settings(root);
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
