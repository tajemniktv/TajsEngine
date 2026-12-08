#include "editor/render_preferences.h"
#include "engine/assets/derived_data_preferences.h"
#include "engine/scene/render_settings.h"
#include "engine/scene/native_level.h"
#include "engine/renderer/frame/frame_options.h"

#include <algorithm>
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

} // namespace

int wmain(int argc, wchar_t** argv) {
    try {
        expect(argc == 2, "Pass the settings test directory.");
        const std::filesystem::path root(argv[1]);
        std::filesystem::create_directories(root);
        check_editor(root);
        check_cache(root);
        check_render();
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
