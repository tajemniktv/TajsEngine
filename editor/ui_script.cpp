#include "editor/ui_script.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <climits>
#include <cmath>
#include <fstream>
#include <format>
#include <limits>
#include <optional>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace tajs::editor {
namespace {
constexpr auto action_names = std::to_array<std::string_view>(
    {"activate", "focus", "set-value", "increment", "decrement", "expand", "collapse", "scroll-into-view", "toggle", "select",
     "add-to-selection", "remove-from-selection", "scroll", "set-scroll-percent", "select-text", "reveal-text"});
constexpr auto role_names = std::to_array<std::string_view>(
    {"none",   "window",     "panel",     "group", "label",     "button",   "toggle", "text-field", "slider",
     "image",  "tree",       "tree-item", "grid",  "grid-item", "tab-list", "tab",    "menu",       "menu-item",
     "dialog", "scroll-bar", "splitter",  "list",  "list-item", "table",    "row",    "cell",       "header"});
static_assert(action_names.size() == static_cast<std::size_t>(ui::Action::RevealText) + 1ULL);
static_assert(role_names.size() == static_cast<std::size_t>(ui::Role::Header) + 1ULL);

std::string_view role_name(ui::Role role) { return role_names[static_cast<std::size_t>(role)]; }
std::string_view action_name(ui::Action action) { return action_names[static_cast<std::size_t>(action)]; }

std::optional<ui::Action> action_from_name(std::string_view const name) {
    auto const item = std::ranges::find(action_names, name);
    return item == action_names.end() ? std::nullopt : std::optional{static_cast<ui::Action>(item - action_names.begin())};
}

std::optional<std::uint32_t> key_from_name(std::string_view const name) {
    if (name.size() == 1 && ((name.front() >= 'A' && name.front() <= 'Z') || (name.front() >= '0' && name.front() <= '9'))) {
        return static_cast<std::uint32_t>(name.front());
    }
    constexpr std::array named{std::pair{"Enter", VK_RETURN}, std::pair{"Escape", VK_ESCAPE},  std::pair{"Delete", VK_DELETE},
                               std::pair{"Menu", VK_APPS},    std::pair{"Backspace", VK_BACK}, std::pair{"Tab", VK_TAB},
                               std::pair{"Space", VK_SPACE},  std::pair{"Left", VK_LEFT},      std::pair{"Right", VK_RIGHT},
                               std::pair{"Up", VK_UP},        std::pair{"Down", VK_DOWN},      std::pair{"Home", VK_HOME},
                               std::pair{"End", VK_END}};
    if (auto const found = std::ranges::find(named, name, &decltype(named)::value_type::first); found != named.end()) {
        return static_cast<std::uint32_t>(found->second);
    }
    if (name.starts_with('F')) {
        unsigned number = 0;
        auto const [end, error] = std::from_chars(name.data() + 1, name.data() + name.size(), number);
        if (error == std::errc{} && end == name.data() + name.size() && number >= 1 && number <= 24) {
            return static_cast<std::uint32_t>(VK_F1) + number - 1;
        }
    }
    return std::nullopt;
}

std::wstring wide_text(std::string_view const utf8) {
    if (utf8.empty()) {
        return {};
    }
    if (utf8.size() > static_cast<std::size_t>(INT_MAX)) {
        throw std::runtime_error("Text is too long.");
    }
    int const bytes = static_cast<int>(utf8.size());
    int const size = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), bytes, nullptr, 0);
    if (size == 0) {
        throw std::runtime_error("Expected UTF-8 text.");
    }
    std::wstring text(static_cast<std::size_t>(size), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), bytes, text.data(), size) != size) {
        throw std::runtime_error("Could not decode UI script text.");
    }
    return text;
}

std::string utf8_text(std::wstring_view const wide) {
    if (wide.empty()) {
        return {};
    }
    if (wide.size() > static_cast<std::size_t>(INT_MAX)) {
        throw std::runtime_error("Text is too long.");
    }
    int const units = static_cast<int>(wide.size());
    int const size = WideCharToMultiByte(CP_UTF8, 0UL, wide.data(), units, nullptr, 0, nullptr, nullptr);
    if (size == 0) {
        throw std::runtime_error("Could not encode editor text as UTF-8.");
    }
    std::string text(static_cast<std::size_t>(size), '\0');
    if (WideCharToMultiByte(CP_UTF8, 0UL, wide.data(), units, text.data(), size, nullptr, nullptr) != size) {
        throw std::runtime_error("Could not encode editor text as UTF-8.");
    }
    return text;
}

std::string json_quote(std::string_view const value) {
    std::string result = "\"";
    for (unsigned char const ch : value) {
        if (ch == '\\' || ch == '"') {
            result += '\\';
            result += static_cast<char>(ch);
        } else if (ch < 0x20) {
            result += std::format("\\u{:04x}", static_cast<unsigned>(ch));
        } else {
            result += static_cast<char>(ch);
        }
    }
    result += '"';
    return result;
}

std::string json_number(float value) { return std::isfinite(value) ? std::format("{}", value) : "null"; }

constexpr std::string_view json_bool(bool const value) { return value ? "true" : "false"; }

void append_semantic_node(std::string& output, ui::SemanticNode const& node) {
    auto const [x, y, w, h] = node.bounds;
    output += std::format(
        R"({{"id":{},"parent_id":{},"role":{},"label":{},"value":{},"bounds":[{},{},{},{}],"enabled":{},"focused":{},"actions":[)",
        json_quote(node.id), json_quote(node.parent_id), json_quote(role_name(node.role)), json_quote(utf8_text(node.label)),
        json_quote(utf8_text(node.value)), json_number(x), json_number(y), json_number(w), json_number(h), json_bool(node.enabled),
        json_bool(node.focused));
    bool first = true;
    for (auto const action : node.actions) {
        if (!std::exchange(first, false)) {
            output += ',';
        }
        output += json_quote(action_name(action));
    }
    output += "]}";
}

std::optional<std::uint64_t> counter(UiScriptState const& state, std::string_view const name) {
    if (name == "presented") {
        return state.presented;
    }
    if (name == "scene_frames") {
        return state.scene_frames;
    }
    if (name == "path_samples") {
        return state.path_samples;
    }
    if (name == "probes_pending") {
        return state.probes_pending;
    }
    if (name == "temporal_pending") {
        return state.temporal_pending ? 1ULL : 0ULL;
    }
    if (name == "generated_frames") {
        return state.generated_frames;
    }
    if (name == "frame_generation_active") {
        return state.frame_generation_active ? 1ULL : 0ULL;
    }
    if (name == "animation_players") {
        return state.animation_players;
    }
    if (name == "animations_playing") {
        return state.animations_playing;
    }
    if (name == "animation_time_ms") {
        return state.animation_time_ms;
    }
    if (name == "resident_render_views") {
        return state.resident_render_views;
    }
    if (auto const found = state.diagnostics.find(name); found != state.diagnostics.end()) {
        return found->second;
    }
    return std::nullopt;
}

std::optional<std::string> field_value(ui::SemanticNode const& node, std::string_view const field) {
    if (field == "role") {
        return std::string(role_name(node.role));
    }
    if (field == "label") {
        return utf8_text(node.label);
    }
    if (field == "value") {
        return utf8_text(node.value);
    }
    if (field == "enabled") {
        return std::string(json_bool(node.enabled));
    }
    if (field == "focused") {
        return std::string(json_bool(node.focused));
    }
    if (field == "offscreen") {
        return std::string(json_bool(node.bounds.empty()));
    }
    if (field == "selected" && node.capabilities.item) {
        return std::string(json_bool(node.capabilities.item->selected));
    }
    return std::nullopt;
}

std::optional<std::uint64_t> unsigned_number(std::string_view const text) {
    std::uint64_t value = 0ULL;
    auto const    result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size() ? std::optional{value} : std::nullopt;
}

std::optional<bool> compare(std::uint64_t const actual, std::string_view const operation, std::uint64_t const expected) {
    if (operation == "eq") {
        return actual == expected;
    }
    if (operation == "ne") {
        return actual != expected;
    }
    if (operation == "lt") {
        return actual < expected;
    }
    if (operation == "le") {
        return actual <= expected;
    }
    if (operation == "gt") {
        return actual > expected;
    }
    if (operation == "ge") {
        return actual >= expected;
    }
    return std::nullopt;
}

std::vector<std::string> split_tabs(std::string_view line) {
    std::vector<std::string> fields;
    while (true) {
        auto const separator = line.find('\t');
        fields.emplace_back(line.substr(0ULL, separator));
        if (separator == std::string_view::npos) {
            return fields;
        }
        line.remove_prefix(separator + 1ULL);
    }
}
} // namespace

UiScript::UiScript(std::filesystem::path const& path, std::ostream& output) : output_(output), source_(utf8_text(path.wstring())) {
    struct Syntax {
        std::string_view name;
        Operation        operation;
        std::size_t      min_fields;
        std::size_t      max_fields;
    };
    constexpr std::array syntax{
        Syntax{.name = "snapshot", .operation = Operation::Snapshot, .min_fields = 1ULL, .max_fields = 2ULL},
        Syntax{.name = "host", .operation = Operation::Host, .min_fields = 2ULL, .max_fields = 2ULL},
        Syntax{.name = "close-host", .operation = Operation::CloseHost, .min_fields = 1ULL, .max_fields = 1ULL},
        Syntax{.name = "perform", .operation = Operation::Perform, .min_fields = 3ULL, .max_fields = 4ULL},
        Syntax{.name = "edit-activate", .operation = Operation::EditActivate, .min_fields = 4ULL, .max_fields = 6ULL},
        Syntax{.name = "click", .operation = Operation::Click, .min_fields = 2ULL, .max_fields = 3ULL},
        Syntax{.name = "drag", .operation = Operation::Drag, .min_fields = 3ULL, .max_fields = 5ULL},
        Syntax{.name = "pointer", .operation = Operation::Pointer, .min_fields = 5ULL, .max_fields = 5ULL},
        Syntax{.name = "drop-file",
               .operation = Operation::DropFile,
               .min_fields = 3ULL,
               .max_fields = std::numeric_limits<std::size_t>::max()},
        Syntax{.name = "pause-animations", .operation = Operation::PauseAll, .min_fields = 1ULL, .max_fields = 1ULL},
        Syntax{.name = "camera-step", .operation = Operation::CameraStep, .min_fields = 6ULL, .max_fields = 6ULL},
        Syntax{.name = "key", .operation = Operation::Key, .min_fields = 2ULL, .max_fields = 4ULL},
        Syntax{.name = "assert", .operation = Operation::Assert, .min_fields = 4ULL, .max_fields = 4ULL},
        Syntax{.name = "assert-missing", .operation = Operation::AssertMissing, .min_fields = 2ULL, .max_fields = 2ULL},
        Syntax{.name = "remember", .operation = Operation::Remember, .min_fields = 3ULL, .max_fields = 3ULL},
        Syntax{.name = "assert-state", .operation = Operation::AssertState, .min_fields = 4ULL, .max_fields = 4ULL},
        Syntax{.name = "wait", .operation = Operation::Wait, .min_fields = 2ULL, .max_fields = 2ULL},
        Syntax{.name = "wait-file", .operation = Operation::WaitFile, .min_fields = 2ULL, .max_fields = 2ULL},
        Syntax{.name = "wait-for", .operation = Operation::WaitFor, .min_fields = 4ULL, .max_fields = 5ULL},
        Syntax{.name = "wait-state", .operation = Operation::WaitState, .min_fields = 4ULL, .max_fields = 4ULL}};
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        fail(0ULL, "Could not open script.");
    }
    std::size_t line_number = 0ULL;
    std::string line;
    while (std::getline(input, line)) {
        ++line_number;
        if (line_number == 1ULL && line.starts_with("\xef\xbb\xbf")) {
            line.erase(0ULL, 3ULL);
        }
        if (line.ends_with('\r')) {
            line.pop_back();
        }
        if (line.empty() || line.front() == '#') {
            continue;
        }
        try {
            (void)wide_text(line);
        } catch (std::exception const& error) {
            fail(line_number, error.what());
        }
        auto       fields = split_tabs(line);
        auto const spec = std::ranges::find(syntax, fields.front(), &Syntax::name);
        if (spec == syntax.end()) {
            fail(line_number, std::format("Unknown operation {}.", json_quote(fields.front())));
        }
        if (fields.size() < spec->min_fields || fields.size() > spec->max_fields) {
            fail(line_number, std::format("Wrong number of tab-separated fields for {}.", spec->name));
        }
        commands_.push_back({.operation = spec->operation, .line = line_number, .fields = std::move(fields)});
    }
    if (!input.eof()) {
        fail(line_number, "Could not read script.");
    }
    if (commands_.empty()) {
        fail(0ULL, "Script contains no commands.");
    }
}

std::chrono::milliseconds UiScript::delay_remaining(Clock::time_point now) const {
    return now < resume_at_ ? std::chrono::ceil<std::chrono::milliseconds>(resume_at_ - now) : std::chrono::milliseconds::zero();
}

UiScript::StateCondition UiScript::state_condition(Command const& command, UiScriptState const& state) const {
    auto const& fields = command.fields;
    auto const  actual = counter(state, fields[1ULL]);
    auto        expected = unsigned_number(fields[3ULL]);
    if (fields[3ULL].starts_with('$')) {
        if (auto const variable = variables_.find(std::string_view(fields[3ULL]).substr(1ULL)); variable != variables_.end()) {
            expected = variable->second;
        }
    }
    if (!actual || !expected) {
        fail(command.line, "Expected a valid telemetry field and an unsigned integer or saved variable.");
    }
    auto const matched = compare(*actual, fields[2ULL], *expected);
    if (!matched) {
        fail(command.line, std::format("Unknown comparison {}.", json_quote(fields[2ULL])));
    }
    return {*actual, *expected, *matched};
}

bool UiScript::step(ui::Tree& main_tree, UiScriptState const& state, DetachedAssetTree const& detached_asset, Clock::time_point now,
                    FileDrop const& file_drop, CameraStep const& camera_step, InputDispatch const& input_dispatch,
                    HostTree const& host_tree, CloseHost const& close_host, PauseAnimations const& pause_animations) {
    if (done() || waiting_for_frame(state.presented) || now < resume_at_) {
        return false;
    }
    auto const& command = commands_[position_];
    auto*       target = &main_tree;
    if (command.operation != Operation::Host && host_ != "main") {
        target = host_tree ? host_tree(host_) : nullptr;
        if (!target) {
            fail(command.line, "The selected tool window is not open; select host main before continuing.");
        }
    }
    auto& tree = *target;
    if (command.operation == Operation::WaitFile) {
        auto const& name = command.fields[1ULL];
        if (name.empty()) {
            fail(command.line, "Wait-file requires an acknowledgment path.");
        }
        std::error_code error;
        auto const      status = std::filesystem::status(std::filesystem::path(wide_text(name)), error);
        if (error && error != std::errc::no_such_file_or_directory) {
            fail(command.line, std::format("Could not inspect acknowledgment {}: {}.", json_quote(name), error.message()));
        }
        if (std::filesystem::exists(status) && !std::filesystem::is_regular_file(status)) {
            fail(command.line, std::format("Acknowledgment {} is not a regular file.", json_quote(name)));
        }
        if (!std::filesystem::is_regular_file(status)) {
            if (!condition_deadline_) {
                condition_deadline_ = now + std::chrono::seconds(30);
            }
            if (now >= *condition_deadline_) {
                fail(command.line, std::format("Timed out waiting for acknowledgment {}.", json_quote(name)));
            }
            resume_at_ = now + std::chrono::milliseconds(16);
            return false;
        }
        condition_deadline_.reset();
    }
    if (command.operation == Operation::WaitFor) {
        auto const& fields = command.fields;
        auto const  timeout = fields.size() == 5ULL ? unsigned_number(fields[4ULL]) : std::optional<std::uint64_t>{30'000};
        if (!timeout || *timeout > 600'000) {
            fail(command.line, "Expected a wait-for timeout from 0 to 600000 milliseconds.");
        }
        auto const                 nodes = tree.semantics();
        auto const                 widget = std::ranges::find(nodes, fields[1ULL], &ui::SemanticNode::id);
        bool const                 prefix = fields[2ULL] == "label-prefix" || fields[2ULL] == "value-prefix";
        std::string_view const     field = prefix ? std::string_view(fields[2ULL]).substr(0, fields[2ULL].size() - 7U) : fields[2ULL];
        bool                       matched = false;
        std::optional<std::string> actual;
        if (widget != nodes.end()) {
            actual = field_value(*widget, field);
            if (!actual) {
                fail(command.line, std::format("Unknown semantic field {}.", fields[2ULL]));
            }
            matched = prefix ? actual->starts_with(fields[3ULL]) : *actual == fields[3ULL];
        }
        if (!matched) {
            if (!condition_deadline_) {
                condition_deadline_ = now + std::chrono::milliseconds(*timeout);
            }
            if (now >= *condition_deadline_) {
                fail(command.line,
                     std::format("Timed out waiting for widget {} to have {} {}; current value is {}.", json_quote(fields[1ULL]),
                                 fields[2ULL], json_quote(fields[3ULL]), actual ? json_quote(*actual) : "widget missing"));
            }
            resume_at_ = now + std::chrono::milliseconds(16);
            return false;
        }
        condition_deadline_.reset();
    }
    if (command.operation == Operation::WaitState) {
        auto const condition = state_condition(command, state);
        if (!condition.matched) {
            if (!condition_deadline_) {
                condition_deadline_ = now + std::chrono::seconds(30);
            }
            if (now >= *condition_deadline_) {
                auto const& fields = command.fields;
                fail(command.line, std::format("Timed out waiting for telemetry {} {} {}; current value is {}.", fields[1ULL], fields[2ULL],
                                               condition.expected, condition.actual));
            }
            resume_at_ = now + std::chrono::milliseconds(16);
            return false;
        }
        condition_deadline_.reset();
    }
    execute(command, tree, state, detached_asset, file_drop, camera_step, input_dispatch, host_tree, close_host, pause_animations, now);
    last_presented_ = state.presented;
    ++position_;
    if (done()) {
        report("complete", commands_.back(), state);
    }
    return true;
}

void UiScript::execute(Command const& command, ui::Tree& tree, UiScriptState const& state, DetachedAssetTree const& detached_asset,
                       FileDrop const& file_drop, CameraStep const& camera_step, InputDispatch const& input_dispatch,
                       HostTree const& host_tree, CloseHost const& close_host, PauseAnimations const& pause_animations,
                       Clock::time_point now) {
    auto const& fields = command.fields;
    switch (command.operation) {
        case Operation::Host:
            if (fields[1ULL] != "main" && (!host_tree || !host_tree(fields[1ULL]))) {
                fail(command.line, "The requested tool window is not open.");
            }
            host_ = fields[1ULL];
            report("host", command, state);
            break;
        case Operation::CloseHost: {
            auto const previous = host_;
            if (host_ == "main" || !close_host || !close_host(host_)) {
                fail(command.line, "Close-host requires an open tool window.");
            }
            // The normal close message may retire the tool on the next update.
            // Subsequent commands must not keep borrowing its semantic tree.
            host_ = "main";
            report("close-host", command, state, std::format(R"(,"closed_host":{})", json_quote(previous)));
            break;
        }
        case Operation::PauseAll:
            if (!pause_animations || state.animation_players == 0) {
                fail(command.line, "A Scene with animation players is required.");
            }
            pause_animations();
            report("pause-animations", command, state);
            break;
        case Operation::CameraStep: {
            std::array<float, 5> values{};
            for (std::size_t index = 0; index < values.size(); ++index) {
                auto const& text = fields[index + 1];
                auto const  parsed = std::from_chars(text.data(), text.data() + text.size(), values[index]);
                if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !std::isfinite(values[index])) {
                    fail(command.line, "Camera step requires finite forward/right/up distances and yaw/pitch radians.");
                }
            }
            if (!camera_step || !camera_step(values[0], values[1], values[2], values[3], values[4])) {
                fail(command.line, "A live Scene viewport is required for a camera step.");
            }
            report("camera-step", command, state);
            break;
        }
        case Operation::DropFile: {
            auto const nodes = tree.semantics();
            auto const target = std::ranges::find(nodes, fields[1ULL], &ui::SemanticNode::id);
            if (target == nodes.end() || !target->enabled || target->bounds.width <= 0.0F || target->bounds.height <= 0.0F || !file_drop) {
                fail(command.line, "The file-drop target is unavailable.");
            }
            ui::Point const center{target->bounds.x + target->bounds.width * 0.5F, target->bounds.y + target->bounds.height * 0.5F};
            std::vector<std::filesystem::path> paths;
            for (std::size_t i = 2; i < fields.size(); ++i) {
                paths.emplace_back(wide_text(fields[i]));
            }
            if (!file_drop(std::move(paths), center)) {
                fail(command.line, "The content target rejected the file drop.");
            }
            report("drop-file", command, state, std::format(R"(,"id":{},"path":{})", json_quote(fields[1ULL]), json_quote(fields[2ULL])));
            break;
        }
        case Operation::WaitFor: {
            report("wait-for", command, state,
                   std::format(R"(,"id":{},"field":{},"value":{})", json_quote(fields[1ULL]), json_quote(fields[2ULL]),
                               json_quote(fields[3ULL])));
            break;
        }
        case Operation::WaitFile:
            report("wait-file", command, state, std::format(R"(,"path":{})", json_quote(fields[1ULL])));
            break;
        case Operation::Snapshot: {
            auto       details = std::format(R"(,"label":{},"nodes":[)", json_quote(fields.size() == 2ULL ? fields[1ULL] : ""));
            auto const nodes = tree.semantics();
            bool       first = true;
            for (auto const& node : nodes) {
                if (!std::exchange(first, false)) {
                    details += ',';
                }
                append_semantic_node(details, node);
            }
            details += ']';
            report("snapshot", command, state, details);
            break;
        }
        case Operation::Perform: {
            auto const action = action_from_name(fields[2ULL]);
            if (!action) {
                fail(command.line, std::format("Unknown action {}.", json_quote(fields[2ULL])));
            }
            std::string_view const argument = fields.size() == 4ULL ? fields[3ULL] : std::string_view{};
            if (!tree.perform(fields[1ULL], *action, wide_text(argument))) {
                fail(command.line, std::format("Widget {} rejected {}.", json_quote(fields[1ULL]), action_name(*action)));
            }
            report("perform", command, state,
                   std::format(R"(,"id":{},"action":{},"value":{})", json_quote(fields[1ULL]), json_quote(fields[2ULL]),
                               json_quote(argument)));
            break;
        }
        case Operation::EditActivate: {
            auto const edit_tree = [&](std::string_view host) -> ui::Tree* {
                if (host == "main") {
                    return host_tree ? host_tree(host) : &tree;
                }
                auto const id = assets::parse_asset_id(host);
                return id ? detached_asset(id) : nullptr;
            };
            auto const  edit_host = fields.size() >= 5ULL ? std::string_view{fields[4ULL]} : std::string_view{"main"};
            auto const  activation_host = fields.size() == 6ULL ? std::string_view{fields[5ULL]} : edit_host;
            auto* const source = edit_tree(edit_host);
            auto* const target = edit_tree(activation_host);
            if (!source || !target) {
                fail(command.line, "The requested detached asset document is not open.");
            }
            auto const focused = [&] {
                auto const* widget = source->focused();
                return widget && widget->id == fields[1ULL] && widget->role == ui::Role::TextField;
            };
            auto const value = wide_text(fields[2ULL]);
            // Use keyboard editing, not SetValue (which immediately commits).
            // Activating the button before the next frame exercises pending edits.
            if (!source->perform(fields[1ULL], ui::Action::Focus, {}) || !focused() ||
                !source->dispatch({.type = ui::InputType::KeyDown, .key = 'A', .control = true}) ||
                !source->dispatch({.type = ui::InputType::Text, .text = value}) || !focused() ||
                !target->perform(fields[3ULL], ui::Action::Activate, {})) {
                fail(command.line, "Could not type into the focused field and activate the button in one step.");
            }
            report("edit-activate", command, state,
                   std::format(R"(,"field":{},"value":{},"button":{},"host":{},"activation_host":{})", json_quote(fields[1ULL]),
                               json_quote(fields[2ULL]), json_quote(fields[3ULL]), json_quote(edit_host), json_quote(activation_host)));
            break;
        }
        case Operation::Pointer: {
            constexpr std::array actions{std::pair{"down", ui::InputType::PointerDown}, std::pair{"move", ui::InputType::PointerMove},
                                         std::pair{"up", ui::InputType::PointerUp}, std::pair{"cancel", ui::InputType::PointerCancel}};
            auto const           action = std::ranges::find(actions, fields[1ULL], &decltype(actions)::value_type::first);
            if (action == actions.end()) {
                fail(command.line, "Pointer action must be down, move, up, or cancel.");
            }
            std::array<float, 2U> coordinates{};
            for (std::size_t index = 0U; index < coordinates.size(); ++index) {
                auto const& text = fields[index + 3U];
                auto const  parsed = std::from_chars(text.data(), text.data() + text.size(), coordinates[index]);
                if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size() || !std::isfinite(coordinates[index])) {
                    fail(command.line, "Pointer coordinates must be finite normalized widget coordinates.");
                }
            }
            auto const nodes = tree.semantics();
            auto const widget = std::ranges::find(nodes, fields[2ULL], &ui::SemanticNode::id);
            if (widget == nodes.end() || !widget->enabled || widget->bounds.empty()) {
                fail(command.line, "Pointer reference widget must be present, enabled and nonempty.");
            }
            ui::Point const position{widget->bounds.x + widget->bounds.width * coordinates[0],
                                     widget->bounds.y + widget->bounds.height * coordinates[1]};
            if (!std::isfinite(position.x) || !std::isfinite(position.y)) {
                fail(command.line, "Pointer coordinates exceed the supported widget position range.");
            }
            // Separate commands run on separate presented frames. Coordinates
            // outside [0,1] deliberately exercise captured drags beyond a widget.
            if (!tree.dispatch({.type = action->second, .position = position, .button = ui::PointerButton::Left})) {
                fail(command.line, "The pointer target or captured widget did not accept the event.");
            }
            report("pointer", command, state,
                   std::format(R"(,"action":{},"id":{},"u":{},"v":{})", json_quote(fields[1ULL]), json_quote(fields[2ULL]),
                               json_number(coordinates[0]), json_number(coordinates[1])));
            break;
        }
        case Operation::Click:
        case Operation::Drag: {
            auto const nodes = tree.semantics();
            auto const center = [&](std::string const& id) {
                auto const node = std::ranges::find(nodes, id, &ui::SemanticNode::id);
                if (node == nodes.end() || !node->enabled || node->bounds.empty()) {
                    fail(command.line, std::format("Widget {} has no enabled pointer target.", json_quote(id)));
                }
                return ui::Point{node->bounds.x + node->bounds.width * .5F, node->bounds.y + node->bounds.height * .5F};
            };
            bool const drag = command.operation == Operation::Drag;
            bool const right = !drag && fields.size() == 3ULL && fields[2ULL] == "right";
            bool const double_click = !drag && fields.size() == 3ULL && fields[2ULL] == "double";
            if (drag && fields.size() != 3ULL && fields.size() != 5ULL) {
                fail(command.line, "Drag accepts a source, destination, and optional pending field and text.");
            }
            if (!drag && fields.size() == 3ULL && !right && !double_click && fields[2ULL] != "left") {
                fail(command.line, "Click accepts left, right, or double.");
            }
            auto const start = center(fields[1ULL]);
            auto const finish = drag ? center(fields[2ULL]) : start;
            auto const button = right ? ui::PointerButton::Right : ui::PointerButton::Left;
            if (drag && fields.size() == 5ULL) {
                // Type without committing, then press the gizmo in the same event batch.
                // Pointer focus loss must publish the field before the gesture starts.
                auto const focused = [&] {
                    auto const* widget = tree.focused();
                    return widget && widget->id == fields[3ULL] && widget->role == ui::Role::TextField;
                };
                if (!tree.perform(fields[3ULL], ui::Action::Focus, {}) || !focused() ||
                    !tree.dispatch({.type = ui::InputType::KeyDown, .key = 'A', .control = true}) ||
                    !tree.dispatch({.type = ui::InputType::Text, .text = wide_text(fields[4ULL])}) || !focused()) {
                    fail(command.line, "Could not type the pending field before dragging.");
                }
            }
            if (!tree.dispatch(
                    {.type = ui::InputType::PointerDown, .position = start, .button = button, .clicks = double_click ? 2U : 1U})) {
                fail(command.line, "The pointer target did not accept a press.");
            }
            if (drag && !tree.dispatch({.type = ui::InputType::PointerMove, .position = finish})) {
                fail(command.line, "The pointer source did not accept a drag.");
            }
            static_cast<void>(tree.dispatch({.type = ui::InputType::PointerUp, .position = finish, .button = button}));
            report(drag ? "drag" : "click", command, state);
            break;
        }
        case Operation::Key: {
            auto const key = key_from_name(fields[1]);
            if (!key) {
                fail(command.line, "Expected A-Z, 0-9, F1-F24, or a named editing/navigation key.");
            }
            ui::InputEvent   event{.type = ui::InputType::KeyDown, .key = *key};
            std::string_view modifiers = fields.size() >= 3 ? fields[2] : std::string_view{};
            while (!modifiers.empty()) {
                auto const separator = modifiers.find('+');
                auto const modifier = modifiers.substr(0, separator);
                bool*      flag = modifier == "ctrl"    ? &event.control
                                  : modifier == "shift" ? &event.shift
                                  : modifier == "alt"   ? &event.alt
                                                        : nullptr;
                if (flag == nullptr || *flag) {
                    fail(command.line, "Modifiers must be distinct ctrl, shift, or alt names joined with +.");
                }
                *flag = true;
                if (separator == std::string_view::npos) {
                    break;
                }
                modifiers.remove_prefix(separator + 1);
                if (modifiers.empty()) {
                    fail(command.line, "A modifier name must follow +.");
                }
            }
            if (fields.size() == 4 && fields[3] != "handled" && fields[3] != "unhandled") {
                fail(command.line, "Key handling expectation must be handled or unhandled.");
            }
            bool const expected = fields.size() != 4 || fields[3] == "handled";
            // Route through the host so menus and modal shortcuts receive the
            // same keys as native input before falling back to widget dispatch.
            bool const handled = input_dispatch ? input_dispatch(event) : tree.dispatch(event);
            if (handled != expected) {
                fail(command.line,
                     expected ? "The focused widget did not accept the key." : "The focused widget unexpectedly accepted the key.");
            }
            event.type = ui::InputType::KeyUp;
            static_cast<void>(input_dispatch ? input_dispatch(event) : tree.dispatch(event));
            report("key", command, state,
                   std::format(R"(,"key":{},"modifiers":{},"handled":{})", json_quote(fields[1]),
                               json_quote(fields.size() >= 3 ? fields[2] : ""), json_bool(handled)));
            break;
        }
        case Operation::Assert:
        case Operation::AssertMissing: {
            auto const nodes = tree.semantics();
            auto const widget = std::ranges::find(nodes, fields[1ULL], &ui::SemanticNode::id);
            if (command.operation == Operation::AssertMissing) {
                if (widget != nodes.end()) {
                    fail(command.line, std::format("Widget {} is still present.", json_quote(fields[1ULL])));
                }
                report("assert-missing", command, state, std::format(R"(,"id":{})", json_quote(fields[1ULL])));
                break;
            }
            if (widget == nodes.end()) {
                fail(command.line, std::format("Widget {} is missing.", json_quote(fields[1ULL])));
            }
            auto const actual = field_value(*widget, fields[2ULL]);
            if (!actual) {
                fail(command.line, std::format("Unknown semantic field {}.", json_quote(fields[2ULL])));
            }
            if (*actual != fields[3ULL]) {
                fail(command.line, std::format("Widget {} has {} {}, expected {}.", json_quote(fields[1ULL]), fields[2ULL],
                                               json_quote(*actual), json_quote(fields[3ULL])));
            }
            report(
                "assert", command, state,
                std::format(R"(,"id":{},"field":{},"value":{})", json_quote(fields[1ULL]), json_quote(fields[2ULL]), json_quote(*actual)));
            break;
        }
        case Operation::Remember: {
            auto const actual = counter(state, fields[2ULL]);
            if (fields[1ULL].empty() || !actual) {
                fail(command.line, "Expected a variable name and a valid telemetry field.");
            }
            variables_[fields[1ULL]] = *actual;
            report("remember", command, state, std::format(R"(,"variable":{},"value":{})", json_quote(fields[1ULL]), *actual));
            break;
        }
        case Operation::AssertState:
        case Operation::WaitState: {
            auto const condition = state_condition(command, state);
            if (!condition.matched) {
                fail(command.line,
                     std::format("Telemetry {} is {}, expected {} {}.", fields[1ULL], condition.actual, fields[2ULL], condition.expected));
            }
            report(command.operation == Operation::WaitState ? "wait-state" : "assert-state", command, state,
                   std::format(R"(,"field":{},"comparison":{},"expected":{},"actual":{})", json_quote(fields[1ULL]),
                               json_quote(fields[2ULL]), condition.expected, condition.actual));
            break;
        }
        case Operation::Wait: {
            auto const amount = unsigned_number(fields[1ULL]);
            if (auto const maximum = std::chrono::duration_cast<std::chrono::milliseconds>(Clock::time_point::max() - now).count();
                !amount.has_value() || maximum < 0 || *amount > static_cast<std::uint64_t>(maximum)) {
                fail(command.line, "Expected a representable delay in milliseconds.");
            }
            resume_at_ = now + std::chrono::milliseconds(*amount);
            report("wait", command, state, std::format(R"(,"milliseconds":{})", *amount));
            break;
        }
    }
}

void UiScript::report(std::string_view const operation, Command const& command, UiScriptState const& state, std::string_view extra) const {
    auto const& workspace = state.workspace;
    auto const& text = state.text;
    auto const& composition = state.composition;
    auto        evidence = std::format(R"(,"script_host":{},"window_handle":{},"diagnostics":{{)", json_quote(host_), state.window_handle);
    bool        first = true;
    for (auto const& [name, value] : state.diagnostics) {
        if (!std::exchange(first, false)) {
            evidence += ',';
        }
        evidence += std::format("{}:{}", json_quote(name), value);
    }
    evidence += '}';
    evidence += extra;
    output_
        << std::format(
               R"({{"op":{},"line":{},"presented":{},"scene_frames":{},"path_samples":{},"probes_pending":{},"temporal_pending":{},"generated_frames":{},"frame_generation_active":{},"animation_players":{},"animations_playing":{},"animation_time_ms":{},"resident_render_views":{},"ui":{{"rebuilds":{},"rebuild_ms":{:.4f},"draws":{},"draw_ms":{:.4f},"layout_hits":{},"layout_misses":{},"layout_evictions":{},"layout_creation_ms":{:.4f},"format_hits":{},"format_misses":{},"format_evictions":{},"retained_layouts":{},"retained_formats":{},"retained_string_bytes":{},"glyphs":{},"atlas_pages":{},"atlas_evictions":{},"active_faces":{},"batches":{},"compose_frames":{},"compose_cpu_ms":{:.4f},"compose_gpu_samples":{},"compose_gpu_ms":{:.4f}}}{}}})",
               json_quote(operation), command.line, state.presented, state.scene_frames, state.path_samples, state.probes_pending,
               state.temporal_pending, state.generated_frames, state.frame_generation_active, state.animation_players,
               state.animations_playing, state.animation_time_ms, state.resident_render_views, workspace.rebuilds, workspace.rebuild_ms,
               workspace.draws, workspace.draw_ms, text.hits, text.misses, text.evictions, text.creation_ms, text.format_hits,
               text.format_misses, text.format_evictions, text.retained_layouts, text.retained_formats, text.retained_string_bytes,
               composition.glyphs, composition.atlas_pages, composition.atlas_evictions, composition.active_faces, composition.batches,
               composition.frames, composition.cpu_ms, composition.gpu_samples, composition.gpu_ms, evidence)
        << '\n'
        << std::flush;
}

void UiScript::fail(std::size_t line, std::string_view message) const {
    output_ << std::format(R"({{"op":"error","line":{},"message":{}}})", line, json_quote(message)) << '\n' << std::flush;
    throw std::runtime_error(std::format("UI script {}:{}: {}", source_, line, message));
}
} // namespace tajs::editor
