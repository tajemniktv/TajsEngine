#include "editor/ui_script.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <climits>
#include <cmath>
#include <fstream>
#include <format>
#include <optional>
#include <stdexcept>
#include <utility>

namespace tajs::editor
    {
    namespace
        {
        constexpr auto action_names = std::to_array <std::string_view>(
                                                                       {
                                                                       "activate",
                                                                       "focus",
                                                                       "set-value",
                                                                       "increment",
                                                                       "decrement",
                                                                       "expand",
                                                                       "collapse",
                                                                       "scroll-into-view"
                                                                       }
                                                                      );
        constexpr auto role_names = std::to_array <std::string_view>(
                                                                     {
                                                                     "none",
                                                                     "window",
                                                                     "panel",
                                                                     "group",
                                                                     "label",
                                                                     "button",
                                                                     "toggle",
                                                                     "text-field",
                                                                     "slider",
                                                                     "image",
                                                                     "tree",
                                                                     "tree-item",
                                                                     "grid",
                                                                     "grid-item",
                                                                     "tab-list",
                                                                     "tab",
                                                                     "menu",
                                                                     "menu-item",
                                                                     "dialog",
                                                                     "scroll-bar",
                                                                     "splitter"
                                                                     }
                                                                    );
        static_assert(action_names . size() == static_cast <std::size_t>(ui::Action::ScrollIntoView) + 1);
        static_assert(role_names . size() == static_cast <std::size_t>(ui::Role::Splitter) + 1);

        std::string_view role_name(ui::Role role) { return role_names[static_cast <std::size_t>(role)]; }
        std::string_view action_name(ui::Action action) { return action_names[static_cast <std::size_t>(action)]; }

        std::optional <ui::Action> action_from_name(std::string_view name)
            {
            const auto item = std::ranges::find(action_names, name);
            return item == action_names . end() ?
                       std::nullopt :
                       std::optional{static_cast <ui::Action>(item - action_names . begin())};
            }

        std::wstring wide_text(std::string_view utf8)
            {
            if (utf8 . empty())
                {
                return {};
                }
            if (utf8 . size() > static_cast <std::size_t>(INT_MAX))
                {
                throw std::runtime_error("Text is too long.");
                }
            const int bytes = static_cast <int>(utf8 . size());
            const int size  = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8 . data(), bytes, nullptr, 0);
            if (size == 0)
                {
                throw std::runtime_error("Expected UTF-8 text.");
                }
            std::wstring text(static_cast <std::size_t>(size), L'\0');
            if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8 . data(), bytes, text . data(), size) != size)
                throw std::runtime_error("Could not decode UI script text.");
            return text;
            }

        std::string utf8_text(std::wstring_view wide)
            {
            if (wide . empty())
                {
                return {};
                }
            if (wide . size() > static_cast <std::size_t>(INT_MAX))
                {
                throw std::runtime_error("Text is too long.");
                }
            const int units = static_cast <int>(wide . size());
            const int size  = WideCharToMultiByte(CP_UTF8, 0, wide . data(), units, nullptr, 0, nullptr, nullptr);
            if (size == 0)
                {
                throw std::runtime_error("Could not encode editor text as UTF-8.");
                }
            std::string text(static_cast <std::size_t>(size), '\0');
            if (WideCharToMultiByte(CP_UTF8, 0, wide . data(), units, text . data(), size, nullptr, nullptr) != size)
                throw std::runtime_error("Could not encode editor text as UTF-8.");
            return text;
            }

        std::string json_quote(std::string_view value)
            {
            std::string result = "\"";
            for (const unsigned char ch : value)
                {
                if (ch == '\\' || ch == '"')
                    {
                    result += '\\';
                    result += static_cast <char>(ch);
                    }
                else if (ch < 0x20)
                    {
                    result += std::format("\\u{:04x}", static_cast <unsigned>(ch));
                    }
                else
                    {
                    result += static_cast <char>(ch);
                    }
                }
            result += '"';
            return result;
            }

        std::string json_number(float value)
            {
            return std::isfinite(value) ? std::format("{}", value) : "null";
            }

        constexpr std::string_view json_bool(bool value) { return value ? "true" : "false"; }

        void append_semantic_node(std::string & output, const ui::SemanticNode & node)
            {
            const auto [x, y, w, h] = node . bounds;
            output                  += std::format(
                                  R"({{"id":{},"parent_id":{},"role":{},"label":{},"value":{},"bounds":[{},{},{},{}],"enabled":{},"focused":{},"actions":[)",
                                  json_quote(node . id),
                                  json_quote(node . parent_id),
                                  json_quote(role_name(node . role)),
                                  json_quote(utf8_text(node . label)),
                                  json_quote(utf8_text(node . value)),
                                  json_number(x),
                                  json_number(y),
                                  json_number(w),
                                  json_number(h),
                                  json_bool(node . enabled),
                                  json_bool(node . focused)
                                 );
            bool first = true;
            for (const auto action : node . actions)
                {
                if (!std::exchange(first, false))
                    {
                    output += ',';
                    }
                output += json_quote(action_name(action));
                }
            output += "]}";
            }

        std::optional <std::uint64_t> counter(const UiScriptState & state, std::string_view name)
            {
            if (name == "presented")
                return state . presented;
            if (name == "scene_frames")
                return state . scene_frames;
            if (name == "path_samples")
                return state . path_samples;
            return std::nullopt;
            }

        std::optional <std::string> field_value(const ui::SemanticNode & node, std::string_view field)
            {
            if (field == "role")
                return std::string(role_name(node . role));
            if (field == "label")
                return utf8_text(node . label);
            if (field == "value")
                return utf8_text(node . value);
            if (field == "enabled")
                return std::string(json_bool(node . enabled));
            if (field == "focused")
                return std::string(json_bool(node . focused));
            return std::nullopt;
            }

        std::optional <std::uint64_t> unsigned_number(std::string_view text)
            {
            std::uint64_t value  = 0;
            const auto    result = std::from_chars(text . data(), text . data() + text . size(), value);
            return result . ec == std::errc{} && result . ptr == text . data() + text . size() ? std::optional{value} : std::nullopt;
            }

        std::optional <bool> compare(std::uint64_t actual, std::string_view operation, std::uint64_t expected)
            {
            if (operation == "eq")
                return actual == expected;
            if (operation == "ne")
                return actual != expected;
            if (operation == "lt")
                return actual < expected;
            if (operation == "le")
                return actual <= expected;
            if (operation == "gt")
                return actual > expected;
            if (operation == "ge")
                return actual >= expected;
            return std::nullopt;
            }

        std::vector <std::string> split_tabs(std::string_view line)
            {
            std::vector <std::string> fields;
            while (true)
                {
                const auto separator = line . find('\t');
                fields . emplace_back(line . substr(0, separator));
                if (separator == std::string_view::npos)
                    {
                    return fields;
                    }
                line . remove_prefix(separator + 1);
                }
            }
        } // namespace

    UiScript::UiScript(const std::filesystem::path & path, std::ostream & output)
        : output_(output),
          source_(utf8_text(path . wstring()))
        {
        struct Syntax
            {
            std::string_view name;
            Operation        operation;
            std::size_t      min_fields;
            std::size_t      max_fields;
            };
        constexpr std::array syntax{
                Syntax{"snapshot", Operation::Snapshot, 1, 2},
                Syntax{"perform", Operation::Perform, 3, 4},
                Syntax{"assert", Operation::Assert, 4, 4},
                Syntax{"assert-missing", Operation::AssertMissing, 2, 2},
                Syntax{"remember", Operation::Remember, 3, 3},
                Syntax{"assert-state", Operation::AssertState, 4, 4},
                Syntax{"wait", Operation::Wait, 2, 2}
                };
        std::ifstream input(path, std::ios::binary);
        if (!input)
            {
            fail(0, "Could not open script.");
            }
        std::size_t line_number = 0;
        std::string line;
        while (std::getline(input, line))
            {
            ++line_number;
            if (line_number == 1 && line . starts_with("\xef\xbb\xbf"))
                {
                line . erase(0, 3);
                }
            if (line . ends_with('\r'))
                {
                line . pop_back();
                }
            if (line . empty() || line . front() == '#')
                {
                continue;
                }
            try
                {
                (void)wide_text(line);
                }
            catch (const std::exception & error)
                {
                fail(line_number, error . what());
                }
            auto       fields = split_tabs(line);
            const auto spec   = std::ranges::find(syntax, fields . front(), &Syntax::name);
            if (spec == syntax . end())
                {
                fail(line_number, std::format("Unknown operation {}.", json_quote(fields . front())));
                }
            if (fields . size() < spec -> min_fields || fields . size() > spec -> max_fields)
                {
                fail(line_number, std::format("Wrong number of tab-separated fields for {}.", spec -> name));
                }
            commands_ . push_back({spec -> operation, line_number, std::move(fields)});
            }
        if (!input . eof())
            {
            fail(line_number, "Could not read script.");
            }
        if (commands_ . empty())
            {
            fail(0, "Script contains no commands.");
            }
        }

    std::chrono::milliseconds UiScript::delay_remaining(Clock::time_point now) const
        {
        return now < resume_at_ ?
                   std::chrono::ceil <std::chrono::milliseconds>(resume_at_ - now) :
                   std::chrono::milliseconds::zero();
        }

    bool UiScript::step(ui::Tree & tree, const UiScriptState & state, Clock::time_point now)
        {
        if (done() || waiting_for_frame(state . presented) || now < resume_at_)
            {
            return false;
            }
        execute(commands_[position_], tree, state, now);
        last_presented_ = state . presented;
        ++position_;
        if (done())
            {
            report("complete", commands_ . back(), state);
            }
        return true;
        }

    void UiScript::execute(const Command & command, ui::Tree & tree, const UiScriptState & state, Clock::time_point now)
        {
        const auto & fields = command . fields;
        switch (command . operation)
            {
            case Operation::Snapshot:
                {
                auto       details = std::format(R"(,"label":{},"nodes":[)", json_quote(fields . size() == 2 ? fields[1] : ""));
                const auto nodes   = tree . semantics();
                bool       first   = true;
                for (const auto & node : nodes)
                    {
                    if (!std::exchange(first, false))
                        {
                        details += ',';
                        }
                    append_semantic_node(details, node);
                    }
                details += ']';
                report("snapshot", command, state, details);
                break;
                }
            case Operation::Perform:
                {
                const auto action = action_from_name(fields[2]);
                if (!action)
                    {
                    fail(command . line, std::format("Unknown action {}.", json_quote(fields[2])));
                    }
                const std::string_view argument = fields . size() == 4 ? fields[3] : std::string_view{};
                if (!tree . perform(fields[1], *action, wide_text(argument)))
                    {
                    fail(command . line, std::format("Widget {} rejected {}.", json_quote(fields[1]), action_name(*action)));
                    }
                report(
                       "perform",
                       command,
                       state,
                       std::format(
                                   R"(,"id":{},"action":{},"value":{})",
                                   json_quote(fields[1]),
                                   json_quote(fields[2]),
                                   json_quote(argument)
                                  )
                      );
                break;
                }
            case Operation::Assert:
            case Operation::AssertMissing:
                {
                const auto nodes  = tree . semantics();
                const auto widget = std::ranges::find(nodes, fields[1], &ui::SemanticNode::id);
                if (command . operation == Operation::AssertMissing)
                    {
                    if (widget != nodes . end())
                        {
                        fail(command . line, std::format("Widget {} is still present.", json_quote(fields[1])));
                        }
                    report("assert-missing", command, state, std::format(R"(,"id":{})", json_quote(fields[1])));
                    break;
                    }
                if (widget == nodes . end())
                    {
                    fail(command . line, std::format("Widget {} is missing.", json_quote(fields[1])));
                    }
                const auto actual = field_value(*widget, fields[2]);
                if (!actual)
                    {
                    fail(command . line, std::format("Unknown semantic field {}.", json_quote(fields[2])));
                    }
                if (*actual != fields[3])
                    {
                    fail(
                         command . line,
                         std::format(
                                     "Widget {} has {} {}, expected {}.",
                                     json_quote(fields[1]),
                                     fields[2],
                                     json_quote(*actual),
                                     json_quote(fields[3])
                                    )
                        );
                    }
                report(
                       "assert",
                       command,
                       state,
                       std::format(
                                   R"(,"id":{},"field":{},"value":{})",
                                   json_quote(fields[1]),
                                   json_quote(fields[2]),
                                   json_quote(*actual)
                                  )
                      );
                break;
                }
            case Operation::Remember:
                {
                const auto actual = counter(state, fields[2]);
                if (fields[1] . empty() || !actual)
                    {
                    fail(command . line, "Expected a variable name and a valid telemetry field.");
                    }
                variables_[fields[1]] = *actual;
                report("remember", command, state, std::format(R"(,"variable":{},"value":{})", json_quote(fields[1]), *actual));
                break;
                }
            case Operation::AssertState:
                {
                const auto actual   = counter(state, fields[1]);
                auto       expected = unsigned_number(fields[3]);
                if (fields[3] . starts_with('$'))
                    {
                    const auto variable = variables_ . find(std::string_view(fields[3]) . substr(1));
                    if (variable != variables_ . end())
                        {
                        expected = variable -> second;
                        }
                    }
                if (!actual || !expected)
                    {
                    fail(command . line, "Expected a valid telemetry field and an unsigned integer or saved variable.");
                    }
                const auto accepted = compare(*actual, fields[2], *expected);
                if (!accepted)
                    {
                    fail(command . line, std::format("Unknown comparison {}.", json_quote(fields[2])));
                    }
                if (!*accepted)
                    {
                    fail(command . line, std::format("Telemetry {} is {}, expected {} {}.", fields[1], *actual, fields[2], *expected));
                    }
                report(
                       "assert-state",
                       command,
                       state,
                       std::format(
                                   R"(,"field":{},"comparison":{},"expected":{},"actual":{})",
                                   json_quote(fields[1]),
                                   json_quote(fields[2]),
                                   *expected,
                                   *actual
                                  )
                      );
                break;
                }
            case Operation::Wait:
                {
                const auto amount  = unsigned_number(fields[1]);
                const auto maximum = std::chrono::duration_cast <std::chrono::milliseconds>(Clock::time_point::max() - now) . count();
                if (!amount || maximum < 0 || *amount > static_cast <std::uint64_t>(maximum))
                    {
                    fail(command . line, "Expected a representable delay in milliseconds.");
                    }
                resume_at_ = now + std::chrono::milliseconds(*amount);
                report("wait", command, state, std::format(R"(,"milliseconds":{})", *amount));
                break;
                }
            }
        }

    void UiScript::report(
            std::string_view      operation,
            const Command &       command,
            const UiScriptState & state,
            std::string_view      extra
            ) const
        {
        const auto & workspace   = state . workspace;
        const auto & text        = state . text;
        const auto & composition = state . composition;
        output_ << std::format(
                               R"({{"op":{},"line":{},"presented":{},"scene_frames":{},"path_samples":{},"ui":{{"rebuilds":{},"rebuild_ms":{:.4f},"draws":{},"draw_ms":{:.4f},"layout_hits":{},"layout_misses":{},"layout_creation_ms":{:.4f},"glyphs":{},"atlas_pages":{},"batches":{},"compose_frames":{},"compose_cpu_ms":{:.4f},"compose_gpu_samples":{},"compose_gpu_ms":{:.4f}}}{}}})",
                               json_quote(operation),
                               command . line,
                               state . presented,
                               state . scene_frames,
                               state . path_samples,
                               workspace . rebuilds,
                               workspace . rebuild_ms,
                               workspace . draws,
                               workspace . draw_ms,
                               text . hits,
                               text . misses,
                               text . creation_ms,
                               composition . glyphs,
                               composition . atlas_pages,
                               composition . batches,
                               composition . frames,
                               composition . cpu_ms,
                               composition . gpu_samples,
                               composition . gpu_ms,
                               extra
                              )
                << '\n' << std::flush;
        }

    void UiScript::fail(std::size_t line, std::string_view message) const
        {
        output_ << std::format(R"({{"op":"error","line":{},"message":{}}})", line, json_quote(message)) << '\n' << std::flush;
        throw std::runtime_error(std::format("UI script {}:{}: {}", source_, line, message));
        }
    } // namespace tajs::editor
