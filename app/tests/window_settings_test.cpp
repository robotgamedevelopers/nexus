// The settings a window takes and refuses (scripts/views/window_settings.star) against what v1.0.80's own window said to
// the same changes, one by one: tests/fixtures/v1-parity/window-settings/answers.tsv, recorded by tools/window-settings.
//
//   app_window_settings_test <repo> <first> <step>            every <step>th change from <first>
//   app_window_settings_test <repo> <first> <step> applies    every <step>th setting: it changes something the engine asks the
//                                                             game for, or nexus_ui refuses to set it, never both or neither
//
// Pure: no clock, no sockets, no network, no files written.
#include "app/starlark/json_lite.h"
#include "app/starlark/starlark.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

using namespace nexus::starlark;
using detail::json_escape;

constexpr char kSettings[] = "scripts/views/window_settings.star";

std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + path.string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::vector<ModuleSource> view_modules(const std::string& repo) {
    std::vector<ModuleSource> modules;
    for (const auto& entry : std::filesystem::directory_iterator(repo + "/scripts/views")) {
        if (entry.path().extension() == ".star") {
            modules.push_back({"scripts/views/" + entry.path().filename().string(), read_file(entry.path())});
        }
    }
    return modules;
}

// {"a": {"b": value}} for the key "a.b", both given as JSON.
std::string layer_of(const std::string& key_json, const std::string& value) {
    std::string layer = value;
    std::string key = key_json.substr(1, key_json.size() - 2);
    while (true) {
        const auto dot = key.rfind('.');
        layer = "{" + json_escape(dot == key.npos ? key : key.substr(dot + 1)) + ":" + layer + "}";
        if (dot == key.npos) return layer;
        key.resize(dot);
    }
}

// Where v2 refuses a value that v1's nexus_ui took. Each is one v1's own window then failed on, or put aside.
const std::map<std::string, std::string> kStricter = {
    {"lock_idle_minutes", "v1 took any value and its window ran with 10 (src/window_app.cpp lockIdleSecondsFrom)"},
    {"overlay_opacity", "v1 read true as 1"},
    {"account_picker_keys", "v1's rules failed once the accounts were open"},
    {"account_switch_keys", "v1's rules failed once an AI had accounts"},
    {"clock", "v1's rules failed at the clock"},
    {"close_session", "v1's rules failed at /close"},
    {"command_help", "v1's rules failed at /help"},
    {"find_bar_keys", "v1's rules failed once the find bar was open"},
    {"help", "v1 said at /help that it could not show the sheet"},
    {"limit_choice_keys", "v1's rules failed at the out-of-credits card"},
    {"output_selection_keys", "v1's rules failed once a reply was selected"},
    {"phone", "v1's rules failed on a phone"},
    {"quote_style", "v1 drew a quote's bar from it, and none from a text"},
    {"tab_labels", "v1's rules failed once there was a tab"},
    {"account_menu", "v1 read a list as no settings"},
    {"prompt_style", "v1 read a list as no settings"},
    {"transcript_style", "v1 read a list as no settings"},
};

std::string without_digits(std::string text) {
    text.erase(std::remove_if(text.begin(), text.end(), [](unsigned char c) { return c >= '0' && c <= '9'; }), text.end());
    return text;
}

// Everything the engine asks the game for (app/engine: window_host.cpp, window_key_rules.cpp, prompt_keys.cpp,
// window_sounds.cpp, window_overlay.cpp), in the states where the parts of the window show. ask(name, layer) is one answer.
constexpr char kProbe[] = R"star(
load("scripts/views/window.star", "event", "frame")
load("scripts/views/window_config.star", "client_config")
load("scripts/views/window_prompt.star", "prompt_actions", "prompt_chords")
load("scripts/views/window_overlay.star", overlay_settings = "settings")
load("scripts/views/window_rules.star", "key_chords", "session_key")
load("scripts/views/window_sounds.star", sound_event = "event", cue = "cue")

_TABS = [
    {"id": "1", "kind": "dashboard", "ai": "", "title": "sprint"},
    {"id": "2", "kind": "ai", "ai": "ada", "title": "ada", "account": {"label": "work", "auto": False, "email": "ada@example.com"}},
    {"id": "3", "kind": "ai", "ai": "bo", "title": "bo", "account": {"label": "home", "auto": True, "email": "bo@example.com"}},
    {"id": "4", "kind": "terminal", "ai": "", "title": "shell"},
]
_SESSIONS = [
    {"id": "44", "name": "", "look": "pulse", "shown": False}, {"id": "31", "name": "the build", "look": "red", "shown": True},
    {"id": "30", "name": "notes", "look": "outline", "shown": False}, {"id": "29", "name": "old", "look": "grey", "shown": False},
]
_RESETS = {"weekday": 1, "day": 2, "month": 3, "year": 2026, "hour": 15, "minute": 4}

def _state(selected = "2", platform = "linux", **over):
    out = {
        "window": {"width": 1000, "height": 780, "platform": platform, "version": "2.0.0"},
        "clock": {"weekday": 2, "day": 3, "month": 4, "year": 2026, "hour": 9, "minute": 5, "second": 7},
        "lock": {"locked": False}, "link": {"ready": True},
        "tabs": {"tabs": _TABS, "selected": selected},
        "session": {"id": "31", "ai": "ada", "hide": True, "problem": "Not sent.", "sign_in": "No.", "cut": "Cut.",
                    "credits": {"account": "ada@example.com", "resets": _RESETS}},
        "cursor": {"session": "31", "look": "pulse", "agents": 3, "nudges": 1, "others": [{"session": "44", "look": "red", "agents": 0}]},
        "prompt": {"empty": False, "held": True, "focused": True, "top": 700},
        "menu": {"open": "", "sessions": _SESSIONS}, "modal": {"open": ""}, "secrets": {"ask": None},
        "find": {"open": False}, "transcript": {"serial": 1, "session": "31", "what": "", "selected": True}, "terminal": {},
    }
    if selected in ["1", "4"]:
        out["session"] = {}
    out.update(over)
    return out

def _find(total, **more):
    return dict({"open": True, "query": "a", "focus": 1, "current": 1, "total": total, "capped": False, "loading": False}, **more)

def _ask(kind):
    return {"ask": {"kind": kind, "id": "4", "account": "work", "what": "KEY", "asker": "ada", "why": "", "own": "", "provider": ""}}

def _locked(platform, reason, **more):
    return _state(platform = platform, lock = dict({"locked": True, "prompting": False, "reason": reason, "detail": "why"}, **more))

_FRAMES = {
    "conversation": _state(find = _find(0)),
    "conversation, a Mac": _state(platform = "macos", find = _find(3)),
    "another": _state(selected = "3", find = _find(3, loading = True)),
    "under a camera": dict(_state(platform = "macos"), window = {"width": 1000, "height": 780, "platform": "macos", "version": "2",
                                                                 "notch": {"left": 400, "top": 0, "right": 600, "bottom": 40}}),
    "under a camera, narrow": dict(_state(platform = "macos"), window = {"width": 640, "height": 780, "platform": "macos", "version": "2",
                                                                         "notch": {"left": 290, "top": 0, "right": 350, "bottom": 40}}),
    "a dashboard": _state(selected = "1"),
    "a terminal": _state(selected = "4"),
    "no link": _state(link = {"ready": False}, tabs = {"tabs": [], "selected": ""}, session = {}),
    "help": _state(modal = {"open": "help"}),
    "help, a Mac": _state(platform = "macos", modal = {"open": "help"}),
    "archive": _state(modal = {"open": "archive", "session": ""}),
    "a secret": _state(modal = {"open": "secret"}, secrets = _ask("secret")),
    "a code": _state(modal = {"open": "secret"}, secrets = _ask("code")),
    "locked, asking": _locked("macos", "", prompting = True),
}
def _more_frames():
    out = {}
    for platform, reasons in [("macos", ["", "sleep", "screen", "switch", "background", "idle"]), ("linux", ["failed", "cancelled"]), ("windows", ["unavailable"])]:
        for reason in reasons:
            out["locked, " + platform + ", " + reason] = _locked(platform, reason)
    return out

_ALL_FRAMES = dict(_FRAMES, **_more_frames())

_PRESSES = [
    dict({"held": False, "busy": False, "queued": 0, "waits": True}, **p) for p in [
        {"key": "Enter", "text": "/close confirm"}, {"key": "Enter", "text": "/close yes"}, {"key": "Enter", "text": "/account"},
        {"key": "Enter", "text": "/nothing"}, {"key": "Enter", "text": "/help"}, {"key": "Enter", "text": "hi", "held": True, "too_long": True},
        {"key": "Enter", "text": "/quit"}, {"key": "Enter", "text": "/secrets a b c"}, {"key": "Enter", "text": "/load"},
        {"key": "Enter", "text": "hi"}, {"key": "clear", "text": "hi"},
    ]
]
_CUES = ["startup", "open", "close", "nudge", "hold", "send", "discard", "tab", "session_close", "session_new", "ready", "copy", "modal_open",
         "select", "confirm", "cancel", "dialog", "step", "session_menu_open", "menu_close", "menu_open"]

def beside(layer, other):
    out = dict(other)
    for name, value in layer.items():
        out[name] = dict(out[name], **value) if type(out.get(name)) == "dict" and type(value) == "dict" else value
    return out

# Whether a layer says anything the shipped settings do not.
def says(layer):
    return client_config(layer) != client_config({})

def names():
    return ["frame:" + name for name in _ALL_FRAMES] + ["small"]

def key_names(layer):
    chords = key_chords({}, "linux")
    mine = key_chords(layer, "linux")
    every = sorted({c: True for c in chords["window"] + mine["window"] + chords["session"] + mine["session"]}.keys())
    return ["event:" + c for c in every]

def ask(name, layer):
    kind, _, what = name.partition(":")
    if kind == "frame":
        return frame(_ALL_FRAMES[what], layer)
    if kind == "event":
        press = {"kind": "key", "chord": what, "repeat": False}
        return [
            event(_state(), press, layer), event(_state(), dict(press, repeat = True), layer), event(_state(find = _find(3)), press, layer),
            session_key(what, False, False, False, layer, "linux"), session_key(what, False, True, False, layer, "linux"),
            event(_locked("linux", ""), press, layer), event(_state(modal = {"open": "archive", "session": ""}), press, layer),
            event(_state(selected = "4"), press, layer),
        ]
    return [
        key_chords(layer, "linux"), prompt_chords(layer, "linux"), prompt_chords(layer, "macos"), [prompt_actions(p, layer) for p in _PRESSES],
        [cue(c, layer) for c in _CUES], overlay_settings(layer),
    ]
)star";

// What a call gave, as text; its error where it failed.
std::string answer(const StarlarkHost& host, const char* module, const char* fn, const std::string& args) {
    std::string out, error;
    return host.call_into(module, fn, args, out, error, nullptr) ? out : "error: " + error;
}

std::vector<std::string> list_of(const std::string& json) {
    detail::JsonValue value;
    std::string why;
    if (!detail::parse_json(json, value, why) || value.as_array() == nullptr) throw std::runtime_error("no list: " + json);
    std::vector<std::string> out;
    for (const auto& item : *value.as_array()) out.push_back(*item.as_string());
    return out;
}

// Settings v1.0.80 takes and does nothing with either: fields it does not know in a section it does not list, retired ones,
// and words nothing says. As v1, they can be set.
const std::vector<std::string> kIdle = {
    "account_menu.no_such_field", "clock.no_such_field", "clock.zone", "close_session.no_such_field", "help", "help.columns", "help.fill", "help.gap",
    "help.key_ink", "help.size", "help.text_size", "message_card.no_such_field", "modals", "prompt_style.caret_aspect", "prompt_style.no_such_field",
    "quote_style.no_such_field", "sounds.chick", "sounds.no_such_cue", "sounds.send.volume", "tab_labels.ai", "tab_style.no_such_field",
    "transcript_style.goal_gap", "transcript_style.goal_label", "transcript_style.goal_max_height_percent", "transcript_style.goal_min_height",
    "transcript_style.read_path_ink", "ui_flags.hide_on_blur", "ui_style.dialog_width", "ui_text.secret_reveal", "ui_text.server_title",
};

// The one setting that is taken and not drawn yet: v1's recorded nexus_ui calls set it (tests/fixtures/v1-parity/ui, C07),
// and v2's window is opaque until the overlay's piece is in (roadmap row 4.8).
constexpr char kNotDrawnYet[] = "overlay_opacity";

// Settings that show only beside another: that one, as the layer that goes with each.
const std::map<std::string, std::string> kBeside = {
    {"transcript_style.tool_chevron_gap", R"({"transcript_style":{"tool_chevron":true}})"},
    {"transcript_style.tool_chevron_ink", R"({"transcript_style":{"tool_chevron":true}})"},
    {"transcript_style.tool_chevron_size", R"({"transcript_style":{"tool_chevron":true}})"},
    {"ui_flags.opaque_history_backdrop", R"({"transcript_style":{"conversation_panel":false}})"},
};

int applies(const std::string& repo, std::size_t first, std::size_t step) {
    CapabilityHost caps;
    StarlarkHost host(caps);
    auto modules = view_modules(repo);
    modules.push_back({"probe.star", kProbe});
    const auto loaded = host.load_modules(modules);
    if (!loaded.ok) throw std::runtime_error("the views do not load: " + loaded.error);

    // The values v1 took, by setting, in the order they were asked.
    std::vector<std::pair<std::string, std::vector<std::string>>> settings;
    std::ifstream in(repo + "/tests/fixtures/v1-parity/window-settings/answers.tsv");
    for (std::string line; std::getline(in, line);) {
        const auto a = line.find('\t'), b = line.rfind('\t');
        if (line.substr(b + 1) != "ok") continue;
        const std::string key = line.substr(0, a), layer = layer_of(key, line.substr(a + 1, b - a - 1));
        if (answer(host, kSettings, "layer_problem", "[" + layer + "]") != "\"\"") continue;
        auto at = std::find_if(settings.begin(), settings.end(), [&](const auto& s) { return s.first == key; });
        if (at == settings.end()) at = settings.insert(settings.end(), {key, {}});
        at->second.push_back(layer);
    }

    std::map<std::string, std::string> before;
    const auto fixed = list_of(answer(host, "probe.star", "names", "[]"));
    const auto ask = [&](const std::string& name, const std::string& layer) {
        return answer(host, "probe.star", "ask", "[" + json_escape(name) + "," + layer + "]");
    };
    const auto ask_before = [&](const std::string& name, const std::string& layer) -> const std::string& {
        const auto at = before.find(name + layer);
        return at != before.end() ? at->second : before.emplace(name + layer, ask(name, layer)).first->second;
    };
    std::size_t failures = 0, asked = 0, live = 0;
    for (std::size_t i = first; i < settings.size(); i += step) {
        const auto& [key, layers] = settings[i];
        const std::string name_of = key.substr(1, key.size() - 2);
        const auto with = kBeside.find(name_of);
        const std::string other = with != kBeside.end() ? with->second : "{}";
        std::string changed, broken;
        bool said = false;
        for (const auto& alone : layers) {
            if (answer(host, "probe.star", "says", "[" + alone + "]") != "true") continue;   // what is shipped, given again
            said = true;
            const std::string layer = with == kBeside.end() ? alone : answer(host, "probe.star", "beside", "[" + alone + "," + other + "]");
            auto names = fixed;
            if (key.find("key") != key.npos || key.find("shortcut") != key.npos || key.find("navigation") != key.npos ||
                key.find("ui_flags") != key.npos || key.find("passes") != key.npos || key.find("tab_types") != key.npos) {
                for (const auto& name : list_of(answer(host, "probe.star", "key_names", "[" + layer + "]"))) names.push_back(name);
            }
            for (const auto& name : names) {
                const auto got = ask(name, layer);
                const auto& was = ask_before(name, other);
                if (was.rfind("error: ", 0) == 0) throw std::runtime_error(name + ": " + was);
                if (got.rfind("error: ", 0) == 0 && broken.empty()) broken = name + " with " + layer.substr(0, 120) + ": " + got;
                if (changed.empty() && got != was) changed = name;
            }
        }
        if (!said || answer(host, kSettings, "check_locked", "[" + key + "]").find("\"ok\":true") == std::string::npos) continue;
        ++asked;
        live += changed.empty() ? 0 : 1;
        const bool set = answer(host, kSettings, "window_applies", "[" + key + ",0]").find("\"applies\":true") != std::string::npos;
        const bool idle = std::find(kIdle.begin(), kIdle.end(), name_of) != kIdle.end();
        if ((idle || name_of == kNotDrawnYet) && changed.empty() && set) continue;
        if (!broken.empty()) {
            ++failures;
            std::fprintf(stderr, "FAILED: %s is taken, and then the game fails: %s\n", key.c_str(), broken.substr(0, 700).c_str());
        }
        if (set != !changed.empty()) {
            ++failures;
            std::fprintf(stderr, set ? "FAILED: %s can be set and changes nothing the engine asks for: read it, or put it on NOT_YET in "
                               "scripts/views/window_settings.star\n"
                                     : "FAILED: %s cannot be set, and it changes something the engine asks for: take it off NOT_YET in "
                                       "scripts/views/window_settings.star\n", key.c_str());
        }
    }
    std::printf("%zu settings asked, %zu change something, %zu failed\n", asked, live, failures);
    return asked != 0 && failures == 0 ? 0 : 1;
}

int run(const std::string& repo, std::size_t first, std::size_t step) {
    CapabilityHost caps;
    StarlarkHost host(caps);
    const auto loaded = host.load_modules(view_modules(repo));
    if (!loaded.ok) throw std::runtime_error("the views do not load: " + loaded.error);

    std::ifstream in(repo + "/tests/fixtures/v1-parity/window-settings/answers.tsv");
    if (!in) throw std::runtime_error("no recorded answers");
    std::size_t line_number = 0, asked = 0, failures = 0, stricter = 0;
    std::uint64_t most_steps = 0;
    for (std::string line; std::getline(in, line); ++line_number) {
        if (line_number % step != first) continue;
        const auto a = line.find('\t'), b = line.rfind('\t');
        if (a == line.npos || a == b) throw std::runtime_error("a line with no answer: " + line);
        const std::string key = line.substr(0, a), value = line.substr(a + 1, b - a - 1), want = line.substr(b + 1);
        if (want.find(" is locked: ") != want.npos || want.find(", which is locked: ") != want.npos) continue;   // app_ui_tool_test
        ++asked;
        std::string out, error;
        EvalStats stats{};
        std::string got;
        if (!host.call_into(kSettings, "layer_problem", "[" + layer_of(key, value) + "]", out, error, &stats)) {
            got = stats.steps >= EvalLimits{}.max_steps ? "too many steps" : "the rules failed";
        } else {
            detail::JsonValue text;
            std::string why;
            if (!detail::parse_json(out, text, why) || text.as_string() == nullptr) throw std::runtime_error("no answer: " + out);
            got = text.as_string()->empty() ? "ok" : *text.as_string();
        }
        most_steps = std::max(most_steps, stats.steps);
        // The place of a binding in the list says nothing: v1's came from its config file's order.
        const bool same = want.rfind("invalid or repeated shortcut", 0) == 0 ? without_digits(got) == without_digits(want)
                          : want == "the rules failed"                       ? got != "ok" && got != "too many steps"
                                                                             : got == want;
        const std::string root = key.substr(1, key.find_first_of(".\"", 1) - 1);
        const bool any_kind = value.front() != '{' || root == "help" || root == "lock_idle_minutes";
        if (!same && want == "ok" && kStricter.count(root) != 0 && (got.rfind(root, 0) == 0 || got == "the rules failed") && any_kind) {
            ++stricter;
            continue;
        }
        if (same) continue;
        if (++failures <= 60) {
            std::fprintf(stderr, "FAILED: %s = %s\n    v1 %s\n    v2 %s%s\n", key.c_str(), value.substr(0, 160).c_str(), want.c_str(),
                         got.c_str(), got == "the rules failed" ? (": " + error).c_str() : "");
        }
    }
    std::printf("%zu changes asked, %zu refused beyond v1, %zu failed; at most %llu steps\n", asked, stricter, failures,
                static_cast<unsigned long long>(most_steps));
    if (most_steps * 2 > EvalLimits{}.max_steps) {
        std::fprintf(stderr, "FAILED: a check takes over half of the steps a call may take\n");
        ++failures;
    }
    return asked != 0 && failures == 0 ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 4 && argc != 5) return 2;
    try {
        if (argc == 5) return applies(argv[1], std::strtoul(argv[2], nullptr, 10), std::strtoul(argv[3], nullptr, 10));
        return run(argv[1], std::strtoul(argv[2], nullptr, 10), std::strtoul(argv[3], nullptr, 10));
    } catch (const std::exception& e) {
        std::fprintf(stderr, "app_window_settings_test: %s\n", e.what());
        return 1;
    }
}
