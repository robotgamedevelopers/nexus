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

// Where v2 refuses to set a value that v1's nexus_ui took. Each is one v1's own window then failed on, or went on without;
// in a layer that is there already it is put aside, and the rest stands.
const std::map<std::string, std::string> kStricter = {
    {"ui_style", "v1 took the ends of 0 to 4096, which Prax cannot draw for a size, a weight, a line or a light (_DRAWN)"},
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
    "help.key_ink", "help.size", "help.text_size", "message_card.no_such_field", "modals", "prompt_style.no_such_field",
    "quote_style.no_such_field", "sounds.chick", "sounds.no_such_cue", "sounds.send.volume", "tab_labels.ai", "tab_style.no_such_field",
    "transcript_style.goal_gap", "transcript_style.goal_label", "transcript_style.goal_max_height_percent", "transcript_style.goal_min_height",
    "transcript_style.read_path_ink", "ui_flags.hide_on_blur", "ui_style.dialog_width", "ui_text.secret_reveal", "ui_text.server_title",
};

// Settings that show only beside another: that one, as the layer that goes with each.
const std::map<std::string, std::string> kBeside = {
    {"transcript_style.tool_chevron_gap", R"({"transcript_style":{"tool_chevron":true}})"},
    {"transcript_style.tool_chevron_ink", R"({"transcript_style":{"tool_chevron":true}})"},
    {"transcript_style.tool_chevron_size", R"({"transcript_style":{"tool_chevron":true}})"},
    {"ui_flags.opaque_history_backdrop", R"({"transcript_style":{"conversation_panel":false}})"},
};

std::string root_of(const std::string& key_json) { return key_json.substr(1, key_json.find_first_of(".\"", 1) - 1); }

// "" when a change at `key` is taken, or, with no key, when a layer that is there already is; else why not.
std::string taken(const StarlarkHost& host, const std::string& layer, const std::string& key, EvalStats* stats = nullptr) {
    std::string out, error, why;
    if (!host.call_into(kSettings, "check_layer", "[" + layer + "," + json_escape(key) + "]", out, error, stats)) {
        return stats != nullptr && stats->steps >= EvalLimits{}.max_steps ? "too many steps" : "the rules failed: " + error;
    }
    detail::JsonValue answer;
    if (!detail::parse_json(out, answer, why) || answer.as_object() == nullptr) throw std::runtime_error("no answer: " + out);
    const auto& object = *answer.as_object();
    return object.at("ok") == detail::JsonValue(true) ? std::string() : *object.at("error").as_string();
}

int applies(const std::string& repo, std::size_t first, std::size_t step) {
    CapabilityHost caps;
    StarlarkHost host(caps);
    auto modules = view_modules(repo);
    modules.push_back({"probe.star", read_file(repo + "/app/tests/window_settings_probe.star")});
    const auto loaded = host.load_modules(modules);
    if (!loaded.ok) throw std::runtime_error("the views do not load: " + loaded.error);

    // The values v1 took, by setting, in the order they were asked: this part's alone. The others' are not checked here.
    std::vector<std::pair<std::string, std::vector<std::string>>> settings;
    std::map<std::string, std::size_t> number;
    std::ifstream in(repo + "/tests/fixtures/v1-parity/window-settings/answers.tsv");
    for (std::string line; std::getline(in, line);) {
        const auto a = line.find('\t'), b = line.rfind('\t');
        if (line.substr(b + 1) != "ok") continue;
        const std::string key = line.substr(0, a);
        if (number.emplace(key, number.size()).first->second % step != first) continue;
        const std::string layer = layer_of(key, line.substr(a + 1, b - a - 1));
        if (!taken(host, layer, key.substr(1, key.size() - 2)).empty()) continue;
        auto at = std::find_if(settings.begin(), settings.end(), [&](const auto& s) { return s.first == key; });
        if (at == settings.end()) at = settings.insert(settings.end(), {key, {}});
        at->second.push_back(layer);
    }

    std::map<std::string, std::string> before;
    const auto all_names = list_of(answer(host, "probe.star", "names", "[]"));
    const auto key_settings = list_of(answer(host, "probe.star", "names_of_keys", "[]"));
    const auto ask = [&](const std::string& name, const std::string& layer) {
        return answer(host, "probe.star", "ask", "[" + json_escape(name) + "," + layer + "]");
    };
    const auto ask_before = [&](const std::string& name, const std::string& layer) -> const std::string& {
        const auto at = before.find(name + layer);
        return at != before.end() ? at->second : before.emplace(name + layer, ask(name, layer)).first->second;
    };
    std::size_t failures = 0, asked = 0, live = 0;
    for (const auto& setting : settings) {
        const std::string& key = setting.first;
        const auto& layers = setting.second;
        const std::string name_of = key.substr(1, key.size() - 2);
        const auto with = kBeside.find(name_of);
        const std::string other = with != kBeside.end() ? with->second : "{}";
        std::string changed, broken;
        bool said = false;
        for (const auto& alone : layers) {
            if (answer(host, "probe.star", "says", "[" + alone + "]") != "true") continue;   // what is shipped, given again
            said = true;
            const std::string layer = with == kBeside.end() ? alone : answer(host, "probe.star", "beside", "[" + alone + "," + other + "]");
            const auto about = [&](const char* word) { return key.find(word) != key.npos; };
            const bool keys = about("key") || about("shortcut") || about("navigation");
            // A map of chords is judged by a chord nothing else has (Command-J in the recorded values): that a binding which
            // does nothing takes a key from one that did is no use of it.
            const bool map = keys && !about("wrap") && !about("repeating");
            if (map && (alone.find("Command+1") != alone.npos || alone.find("Command+N") != alone.npos ||
                        alone.find("Command+Shift+C") != alone.npos)) {
                continue;
            }
            auto names = keys && root_of(key) != "help" ? key_settings : all_names;
            if (keys || about("ui_flags") || about("passes") || about("tab_types")) {
                for (const auto& name : map ? std::vector<std::string>{"event:Command+J"}
                                            : list_of(answer(host, "probe.star", "key_names", "[" + layer + "]"))) {
                    names.push_back(name);
                }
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
        if (idle && changed.empty() && set) continue;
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
    // window_keys, action by action: one that a press runs can be bound, and one that none does is refused by its name.
    const auto actions = list_of(answer(host, "probe.star", "action_names", "[]"));
    for (std::size_t i = first; i < actions.size(); i += step) {
        const auto& action = actions[i];
        const bool acts = answer(host, "probe.star", "action_acts", "[" + json_escape(action) + "]") == "true";
        for (const std::string& asked_as : {std::string("[\"window_keys\",{\"Command+J\":") + json_escape(action) + "}]",
                                           "[\"window_keys.Command+J\"," + json_escape(action) + "]"}) {
            const auto said = answer(host, kSettings, "window_applies", asked_as);
            const bool set = said.find("\"applies\":true") != said.npos;
            if (set == acts && (set || said.find(action) != said.npos)) continue;
            ++failures;
            std::fprintf(stderr, "FAILED: the action %s %s, and %s says %s\n", action.c_str(), acts ? "acts" : "does nothing",
                         asked_as.c_str(), said.c_str());
        }
    }
    std::printf("%zu settings asked, %zu change something, %zu actions, %zu failed\n", asked, live,
                (actions.size() + step - 1 - first) / step, failures);
    return asked != 0 && failures == 0 ? 0 : 1;
}

// A layer as a person has one: some fifty settings v1 took, and one it went on without. All but that one load.
int whole_layer(const StarlarkHost& host) {
    const std::string good =
        R"("clock":{"am":"a","format":"{hour24}:{minute}","months":["1","2","3","4","5","6","7","8","9","10","11","12"],"pm":"p","visible":true},)"
        R"("copy_message_keys":["Command+Y"],"find_keys":{"Command+J":"open"},"hide_when_apps_open":["com.example.launcher"],)"
        R"("message_card":{"fill":"#202020","radius":12,"text_size":30},"modals":{"archive_session":{"title":"Put {session} away?"}},)"
        R"("overlay_opacity":0.9,"prompt_style":{"border":"#404040","caret_ink":"#ff0000","caret_seconds":2,"fill":"#101010","ink":"#eeeeee","width":90},)"
        R"("quote_style":{"outline_width":2,"show_marks":true},"sounds":{"send":{"gain":0.02},"tab":"send"},)"
        R"("tab_labels":{"sprint":"Board"},"tab_style":{"height":60,"ink":"#aaaaaa","selected_fill":"#00ff00","selected_opacity":1,"tab_height":44},)"
        R"("terminal_undo_close_seconds":30,"transcript_style":{"code_fill":"#111111","fill":"#222222","ink":"#dddddd","list_gap_em":1,"radius":10,)"
        R"("scanner_motion":"linear","scanner_seconds":3,"tool_inks":{"Read":"#123456"},"work_lines":5},)"
        R"("ui_colors":{"background":"#101820","clock_ink":"#ffcc00","control_ink":"#fefefe","find_match":"#445566"},)"
        R"("ui_flags":{"hide_on_blur":true,"mac_mode":false,"notch_aware":false},"ui_fonts":{"mono":"Menlo","ui":"Helvetica"},)"
        R"("ui_keys":{"confirm":"F5","next":"F6","previous":"F7"},"ui_palette":{"accent":"#ff8800"},)"
        R"("ui_style":{"body_size":24,"clock_size":20,"entry_gap":30,"line_pitch":36},"ui_text":{"bus_label":"from {sender}","image_copy":"Copy"},)"
        R"("window_keys":{"Command+J":"next_session","Command+K":"stop"})";
    std::string out, error, why;
    detail::JsonValue want, answer;
    if (!detail::parse_json("{" + good + "}", want, why)) throw std::runtime_error("the good layer: " + why);
    int failures = 0;
    for (const char* bad : {R"("lock_idle_minutes":241)", R"("limit_choice_keys":[])", R"("help":5)", R"("account_menu":[])"}) {
        if (!host.call_into(kSettings, "check_layer", "[{" + good + "," + bad + "}]", out, error, nullptr) ||
            !detail::parse_json(out, answer, why)) {
            throw std::runtime_error("the whole layer with " + std::string(bad) + ": " + error + why);
        }
        const auto& object = *answer.as_object();
        const bool ok = object.at("ok") == detail::JsonValue(true);
        if (ok && detail::json_dump(object.at("layer")) == detail::json_dump(want) && object.at("aside").as_array()->size() == 1) continue;
        ++failures;
        std::fprintf(stderr, "FAILED: a person's layer with %s in it: %s\n", bad, out.substr(0, 900).c_str());
    }
    // And another setting is still set over it.
    if (const auto said = taken(host, "{" + good + R"(,"lock_idle_minutes":241})", "ui_colors.clock_ink"); !said.empty()) {
        ++failures;
        std::fprintf(stderr, "FAILED: another setting cannot be set over it: %s\n", said.c_str());
    }
    // Sizes that stop fitting together are refused at the change that does it, whichever setting that is; and a layer that
    // had them already is still changed elsewhere.
    const auto change = [&](const char* layer, const char* key, const char* was) {
        if (!host.call_into(kSettings, "check_layer", std::string("[") + layer + "," + json_escape(key) + "," + was + "]", out, error, nullptr))
            throw std::runtime_error("the sizes: " + error);
        return out.find("\"ok\":true") != out.npos;
    };
    if (change(R"({"ui_style":{"display_line_height":90},"message_card":{"text_size":72}})", "message_card.text_size",
               R"({"ui_style":{"display_line_height":90}})") ||
        !change(R"({"ui_style":{"display_line_height":90},"message_card":{"text_size":72},"overlay_opacity":1})", "overlay_opacity",
                R"({"ui_style":{"display_line_height":90},"message_card":{"text_size":72}})")) {
        ++failures;
        std::fprintf(stderr, "FAILED: sizes that come to too much together\n");
    }
    // The shipped keys given again, with one changed to an action that acts, are taken; a dead action on a new chord is not.
    if (!host.call_into(kSettings, "window_applies", R"(["window_keys",{"Command+N":"new_session","Command+J":"stop"}])", out, error, nullptr) ||
        out.find("\"applies\":true") == out.npos ||
        !host.call_into(kSettings, "window_applies", R"(["window_keys",{"Command+N":"new_session","Command+J":"new_session"}])", out, error, nullptr) ||
        out.find("window_keys new_session yet") == out.npos) {
        ++failures;
        std::fprintf(stderr, "FAILED: a whole window_keys map: %s\n", out.c_str());
    }
    // A dashboard's script is never one of them.
    if (taken(host, R"({"dashboards":{"sprint":{"script":"globalThis.x = 1"}}})", "") != "dashboards is locked to the client profile") {
        ++failures;
        std::fprintf(stderr, "FAILED: a layer brings a dashboard's script\n");
    }
    return failures;
}

int run(const std::string& repo, std::size_t first, std::size_t step) {
    CapabilityHost caps;
    StarlarkHost host(caps);
    const auto loaded = host.load_modules(view_modules(repo));
    if (!loaded.ok) throw std::runtime_error("the views do not load: " + loaded.error);

    std::ifstream in(repo + "/tests/fixtures/v1-parity/window-settings/answers.tsv");
    if (!in) throw std::runtime_error("no recorded answers");
    std::size_t line_number = 0, asked = 0, stricter = 0;
    std::size_t failures = first == 0 ? static_cast<std::size_t>(whole_layer(host)) : 0;
    std::uint64_t most_steps = 0;
    for (std::string line; std::getline(in, line); ++line_number) {
        if (line_number % step != first) continue;
        const auto a = line.find('\t'), b = line.rfind('\t');
        if (a == line.npos || a == b) throw std::runtime_error("a line with no answer: " + line);
        const std::string key = line.substr(0, a), value = line.substr(a + 1, b - a - 1), want = line.substr(b + 1);
        if (want.find(" is locked: ") != want.npos || want.find(", which is locked: ") != want.npos) continue;   // app_ui_tool_test
        ++asked;
        EvalStats stats{};
        std::string got = taken(host, layer_of(key, value), key.substr(1, key.size() - 2), &stats);
        const std::string whole = got;
        if (got.empty()) got = "ok";
        if (got.rfind("the rules failed", 0) == 0) got = "the rules failed";
        most_steps = std::max(most_steps, stats.steps);
        // The place of a binding in the list says nothing: v1's came from its config file's order.
        const bool same = want.rfind("invalid or repeated shortcut", 0) == 0 ? without_digits(got) == without_digits(want)
                          : want == "the rules failed"                       ? got != "ok" && got != "too many steps"
                                                                             : got == want;
        const std::string root = root_of(key);
        // The same value in a layer that is there already: what v1 took never costs a person the layer.
        if (want == "ok") {
            const auto loading = taken(host, layer_of(key, value), "");
            if (!loading.empty()) {
                ++failures;
                std::fprintf(stderr, "FAILED: a layer with %s = %s, which v1 took, does not load: %s\n", key.c_str(),
                             value.substr(0, 160).c_str(), loading.c_str());
            }
        }
        const bool any_kind = root == "ui_style" ? value == "0" || value == "4096"
                                                 : value.front() != '{' || root == "help" || root == "command_help" ||
                                                       root == "lock_idle_minutes";
        if (!same && want == "ok" && kStricter.count(root) != 0 && (got.rfind(root, 0) == 0 || got == "the rules failed") && any_kind) {
            ++stricter;
            continue;
        }
        if (same) continue;
        if (++failures <= 60) {
            std::fprintf(stderr, "FAILED: %s = %s\n    v1 %s\n    v2 %s%s\n", key.c_str(), value.substr(0, 160).c_str(), want.c_str(),
                         got.c_str(), got == "the rules failed" ? (": " + whole).c_str() : "");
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
