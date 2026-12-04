#pragma once

#include "editor/render_preferences.h"
#include "engine/platform/window.h"
#include "engine/renderer/frame/renderer.h"
#include "engine/scene/document.h"

#include <array>

namespace tajs::editor {

constexpr int no_selection = -1;
constexpr int light_selection = -2;

enum class Action : unsigned {
    Open = 100, Save, SaveAs, NewScene, Courtyard, Fixture, Capture, Close, OpenFile,
    Undo, Redo, SelectTool, MoveTool, AddBox, AddColumn, DeleteObject, OpenColor, UseCamera,
    Bookmark, RestoreCamera, ResetCamera, Inspector, Settings, TexturedSample, CornellProject,
    ToggleOcclusion = 304, ToggleReflections, ToggleTimings, ResetSettings, ResetEditorSettings,
    AddPointLight, AddSpotLight, ToggleLightShadows, ToggleGpuCulling,
    ChooseEnvironment, ClearEnvironment, ToggleRayOcclusion, SaveProject,
    ToggleHybridReflections, ToggleTemporalAntialiasing, ToggleDiffuseProbes,
    SelectObject = 400, CommitField, CancelField, SetOutput, SetTechnique, CommitExposure, CancelExposure,
    CommitRenderParameter
};

enum class Field : unsigned {
    Name, X, Y, Z, Width, Height, Depth, Roughness, Metallic,
    LightRed, LightGreen, LightBlue, LightIntensity, LightRange,
    LightDirectionX, LightDirectionY, LightDirectionZ, SpotInner, SpotOuter, Count
};
enum class RenderParameter : unsigned {
    AoRadius, AoIntensity, ReflectionRange, ReflectionStrength, ShadowFilterScale, EnvironmentStrength, EnvironmentYaw,
    ReferenceSamples, ReferenceBounces, CameraNear, CameraFar, ProbeSpacing, ProbeRadius, ProbeStrength, FlySpeed, Count
};

struct Event {
    Action action;
    int index = 0;
    std::wstring value{};
};

class Workspace {
public:
    explicit Workspace(platform::Window &window);
    ~Workspace();
    Workspace(const Workspace &) = delete;
    Workspace &operator=(const Workspace &) = delete;

    std::vector<Event> take_events();
    void set_scene(const scene::SceneDocument &document);
    void set_inspector(const scene::SceneDocument &document, int selection);
    void set_view(std::wstring scene_name, bool dirty, bool move_tool, bool can_undo, bool can_redo,
                  renderer::FrameOptions frame, const EditorPreferences &preferences, const scene::SceneDocument &document);
    void set_status(std::wstring message);
    void set_timings(const renderer::PassTimings &timings, unsigned path_samples);
    void show_settings(bool show);
    void show_open_menu();
    std::optional<DirectX::XMFLOAT3> pick_color(DirectX::XMFLOAT3 color);

private:
    enum class SettingsCategory : unsigned { Lighting, Indirect, Display, Geometry, Reference, Camera };

    struct Button {
        Action action;
        HWND handle;
    };

    HWND button(Action action, const wchar_t *label);
    HWND control(const wchar_t *type, const wchar_t *text, unsigned id, DWORD style);
    HWND combo(unsigned id);
    HWND number_field(unsigned id, UINT_PTR subclass);
    HWND button_handle(Action action) const;
    std::optional<LRESULT> message(UINT type, WPARAM wparam, LPARAM lparam);
    void layout();
    void paint();
    void paint_settings(HDC dc, int side) const;
    void paint_control(const DRAWITEMSTRUCT &item) const;
    void set_field(Field field, const std::wstring &value, bool visible);
    void sync_panels();
    void refresh_settings();
    float render_parameter_value(unsigned index) const;
    std::wstring render_parameter_text(unsigned index) const;
    static LRESULT CALLBACK edit_message(HWND field, UINT message, WPARAM wparam, LPARAM lparam,
                                         UINT_PTR id, DWORD_PTR context);

    platform::Window &window_;
    std::vector<Button> buttons_;
    std::array<HWND, static_cast<unsigned>(Field::Count)> fields_{};
    std::array<bool, static_cast<unsigned>(Field::Count)> field_visible_{};
    std::array<HWND, static_cast<unsigned>(RenderParameter::Count)> render_fields_{};
    HWND outliner_ = nullptr;
    HWND output_choice_ = nullptr;
    HWND technique_choice_ = nullptr;
    HWND exposure_field_ = nullptr;
    HWND settings_category_ = nullptr;
    HWND scene_scope_ = nullptr;
    HWND editor_scope_ = nullptr;
    HWND indirect_effects_ = nullptr;
    HWND indirect_probes_ = nullptr;
    HFONT body_ = nullptr;
    HFONT heading_ = nullptr;
    HFONT title_ = nullptr;
    HBRUSH field_background_ = nullptr;
    HBRUSH panel_background_ = nullptr;
    std::vector<Event> events_;
    std::vector<scene::Shape> object_shapes_;
    std::wstring scene_name_;
    std::wstring object_kind_;
    std::wstring status_;
    std::wstring timing_label_;
    COLORREF color_ = 0;
    RECT center_{};
    unsigned count_ = 0;
    int selection_ = no_selection;
    bool move_tool_ = false;
    bool settings_panel_ = false;
    bool editor_settings_ = false;
    bool probe_settings_ = false;
    bool gpu_timings_ = true;
    bool light_shadows_ = false;
    SettingsCategory category_ = SettingsCategory::Lighting;
    renderer::FrameOptions frame_;
    scene::Environment environment_;
    float camera_near_m_ = scene::Camera::near_clip;
    float camera_far_m_ = scene::Camera::far_clip;
    float camera_speed_mps_ = EditorPreferences::default_camera_speed_mps;
};

} // namespace tajs::editor
