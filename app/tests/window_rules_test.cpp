// The window's rules (scripts/views/window_rules.star and the modules it loads: keys, commands, words, /help) against
// v1.0.80's own answers. tests/fixtures/v1-parity/window-rules holds the states asked about (cases.json) and what v1's
// policy/rules/client/window.star and config.json answered (expected.json); README.md beside them says how they were
// recorded. Every case is asked again here, of v2's scripts, in the same Starlark host the engine runs them in.
//
//   app_window_rules_test <repo>            compares, then checks the LOCKED table by name, the keys by state, and that
//                                           a word, a key, a colour and a layout number changed in the scripts or the
//                                           layer are in the next answer.
//   app_window_rules_test <repo> --record   prints expected.json from the v1 files in <repo>, for a new recording.
//
// Pure: no clock, no sockets, no network, no files written.
#include "app/starlark/json_lite.h"
#include "app/starlark/starlark.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <map>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

namespace {

using namespace nexus::starlark;
using detail::JsonArray;
using detail::JsonObject;
using detail::JsonValue;
using detail::json_dump;

int g_failures = 0;
int g_checks = 0;

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (ok) return;
    ++g_failures;
    if (g_failures <= 40) std::fprintf(stderr, "FAILED: %s\n", what.c_str());
}

std::string read_file(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) throw std::runtime_error("cannot read " + path);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

// A whole number is one value however it was written: 2.0 in a script is 2 in a record.
void whole_numbers(JsonValue& value) {
    if (const auto* d = std::get_if<double>(&value.data)) {
        if (*d > -1e15 && *d < 1e15 && *d == static_cast<double>(static_cast<std::int64_t>(*d))) {
            value = JsonValue(static_cast<std::int64_t>(*d));
        }
    } else if (auto* list = std::get_if<JsonArray>(&value.data)) {
        for (auto& item : *list) whole_numbers(item);
    } else if (auto* object = std::get_if<JsonObject>(&value.data)) {
        for (auto& [key, item] : *object) whole_numbers(item);
    }
}

JsonValue parse(const std::string& text, const std::string& what) {
    JsonValue out;
    std::string why;
    if (!detail::parse_json(text, out, why)) throw std::runtime_error(what + ": " + why);
    whole_numbers(out);
    return out;
}

const JsonValue& at(const JsonValue& object, const std::string& key) {
    static const JsonValue none;
    const auto* o = object.as_object();
    if (o == nullptr) return none;
    const auto it = o->find(key);
    return it == o->end() ? none : it->second;
}

std::string text_of(const JsonValue& value) {
    const auto* s = value.as_string();
    return s != nullptr ? *s : std::string();
}

std::vector<ModuleSource> rule_modules(const std::string& repo) {
    std::vector<ModuleSource> modules;
    for (const char* name : {"theme", "window_config", "window_words", "commands", "window_help", "window_layout", "window_sounds", "window_accounts",
                             // The prompt's chords are among those the rules name (window_prompt.star).
                             "attachments", "reply_images", "window_reply", "window_find", "window_scanner", "secret_words", "window_transcript",
                             "session_labels", "model_names", "window_prompt", "window_rules"}) {
        const std::string path = std::string("scripts/views/") + name + ".star";
        modules.push_back({path, read_file(repo + "/" + path)});
    }
    return modules;
}

class Rules {
public:
    Rules() : host_(caps_) {}

    void load(const std::vector<ModuleSource>& modules) {
        const auto result = host_.load_modules(modules);
        if (!result.ok) throw std::runtime_error("the rules do not load: " + result.error);
    }

    // The answer's JSON, or "error: ..." for a call that failed.
    std::string call(const std::string& module, const std::string& fn, const std::string& args) {
        std::string out;
        std::string error;
        EvalStats stats{};
        if (!host_.call_into(module, fn, args, out, error, &stats)) return "error: " + error;
        most_steps_ = std::max(most_steps_, stats.steps);
        last_ = stats;
        return out;
    }

    std::uint64_t most_steps() const { return most_steps_; }
    const EvalStats& last() const { return last_; }

private:
    CapabilityHost caps_;
    StarlarkHost host_;
    std::uint64_t most_steps_ = 0;
    EvalStats last_{};
};

// The settings a window answer passes on unchanged. They are compared in the cases marked full, and in the
// "shipped-config" record; the others leave them out, so that a record is what the case is about.
const std::vector<std::string> kPassedOn = {
    "account_auto_label", "account_menu", "centered_account_menu", "clock", "dashboards", "hide_when_apps_open",
    "message_card", "modals", "notification_quiet_ais", "overlay_opacity", "prompt_style", "sign_in_on_select", "sounds",
    "tab_style", "terminal_undo_close_kept", "terminal_undo_close_seconds", "transcript_style", "ui_colors", "ui_flags",
    "ui_fonts", "ui_palette", "ui_scroll", "ui_style", "ui_text",
};

// An answer as it is compared. The bindings are a set, one a chord, so their order says nothing (v1's came from maps).
JsonValue compared(const JsonValue& answer, const JsonValue& c) {
    if (text_of(at(c, "event")) != "window" || answer.as_object() == nullptr) return answer;
    JsonObject out = *answer.as_object();
    if (const auto* list = at(answer, "shortcuts").as_array()) {
        JsonArray sorted = *list;
        std::sort(sorted.begin(), sorted.end(),
                  [](const JsonValue& a, const JsonValue& b) { return json_dump(a) < json_dump(b); });
        out["shortcuts"] = JsonValue(std::move(sorted));
    }
    if (!(at(c, "full") == JsonValue(true))) {
        for (const auto& key : kPassedOn) out.erase(key);
    }
    return JsonValue(std::move(out));
}

// v1's rules asked with v1's configuration: config.json with the case's layer merged over it, as v1's reader merged it
// (policy/native/src/ui_layer.rs merge).
constexpr char kRecorder[] = R"star(
load("client/window.star", v1_handle = "handle")

def _merge(base, over):
    out = dict(base)
    for key, value in over.items():
        out[key] = _merge(out[key], value) if type(out.get(key)) == "dict" and type(value) == "dict" else value
    return out

def answer(event, state, layer, config):
    return v1_handle(event, state, _merge(config, layer))
)star";

// config.json's settings that are the server's, which no window rule reads.
const std::vector<std::string> kServerSettings = {
    "account_default", "attention", "auto_accounts", "credits", "driver_messages", "harness_updates", "housekeeping",
    "merge", "process_wall", "server_limits", "take_queue",
};

int record(const std::string& repo) {
    Rules v1;
    v1.load({{"client/accounts.star", read_file(repo + "/policy/rules/client/accounts.star")},
             {"client/window.star", read_file(repo + "/policy/rules/client/window.star")},
             {"record.star", kRecorder}});
    const std::string config = read_file(repo + "/policy/rules/config.json");
    const JsonValue cases = parse(read_file(repo + "/tests/fixtures/v1-parity/window-rules/cases.json"), "cases.json");
    std::printf("{\n");
    for (const auto& c : *cases.as_array()) {
        const std::string args = "[" + json_dump(at(c, "event")) + "," + json_dump(at(c, "state")) + "," +
                                 json_dump(at(c, "layer")) + "," + config + "]";
        const std::string got = v1.call("record.star", "answer", args);
        if (got.rfind("error: ", 0) == 0) throw std::runtime_error(text_of(at(c, "id")) + ": " + got);
        std::printf("%s: %s,\n", json_dump(at(c, "id")).c_str(),
                    json_dump(compared(parse(got, "v1's answer"), c)).c_str());
    }
    JsonObject shipped = *parse(config, "config.json").as_object();
    for (const auto& key : kServerSettings) shipped.erase(key);
    std::printf("\"shipped-config\": %s\n}\n", json_dump(JsonValue(shipped)).c_str());
    return 0;
}

constexpr char kRules[] = "scripts/views/window_rules.star";
constexpr char kConfig[] = "scripts/views/window_config.star";

// The first place two answers differ, for a message a person can read.
std::string difference(const JsonValue& want, const JsonValue& got, const std::string& path) {
    if (want.as_object() != nullptr && got.as_object() != nullptr) {
        std::map<std::string, bool> keys;
        for (const auto& [k, v] : *want.as_object()) keys[k] = true;
        for (const auto& [k, v] : *got.as_object()) keys[k] = true;
        for (const auto& [k, unused] : keys) {
            if (!(at(want, k) == at(got, k))) return difference(at(want, k), at(got, k), path + "." + k);
        }
    }
    if (want.as_array() != nullptr && got.as_array() != nullptr && want.as_array()->size() == got.as_array()->size()) {
        for (std::size_t i = 0; i < want.as_array()->size(); ++i) {
            const auto& w = (*want.as_array())[i];
            const auto& g = (*got.as_array())[i];
            if (!(w == g)) return difference(w, g, path + "[" + std::to_string(i) + "]");
        }
    }
    return path + ": v1 " + json_dump(want).substr(0, 600) + "\n    v2 " + json_dump(got).substr(0, 600);
}

// Where v2 answers otherwise on purpose, each one recorded answer by its case. The owner, 2026-12-11 and 12 (roadmap row
// 4.15; tests/fixtures/v1-parity/restart/README.md, "Which v1"): /restart restarts the AI of the tab, which the server
// does with the command as typed, and the window's own restart is /restart window. v1.0.80's /restart was the window's.
const std::map<std::string, std::string> kDecided = [] {
    std::map<std::string, std::string> out;
    for (const char* key : {"E", "C", "F"}) {
        for (const char* state : {"i0-", "b2h"}) {
            const std::string tail = std::string(key) + "-" + state;
            out["send-22-" + tail] = R"([{"op":"send"}])";
            out["send-23-" + tail] = R"([{"op":"notice","text":"Use /restart on its own to restart this AI's driver, or )"
                                     R"(/restart window to restart this window."}])";
        }
    }
    return out;
}();
// The help sheet's line for it, in the one case that shows the line.
JsonValue decided(const std::string& id, const JsonValue& recorded) {
    if (const auto it = kDecided.find(id); it != kDecided.end()) return parse(it->second, id);
    if (id != "help-unlisted") return recorded;
    std::string text = json_dump(recorded);
    const std::string was = "\"Restart window\"";
    const auto place = text.find(was);
    if (place == std::string::npos) throw std::runtime_error("help-unlisted has no restart line to decide about");
    return parse(text.replace(place, was.size(), "\"Restart AI\""), id);
}

void compare_with_v1(Rules& rules, const std::string& repo) {
    const std::string dir = repo + "/tests/fixtures/v1-parity/window-rules/";
    const JsonValue cases = parse(read_file(dir + "cases.json"), "cases.json");
    const JsonValue expected = parse(read_file(dir + "expected.json"), "expected.json");
    std::size_t compared_cases = 0;
    for (const auto& c : *cases.as_array()) {
        const std::string id = text_of(at(c, "id"));
        const auto config = rules.call(kConfig, "client_config", "[" + json_dump(at(c, "layer")) + "]");
        const auto got = rules.call(kRules, "handle",
                                    "[" + json_dump(at(c, "event")) + "," + json_dump(at(c, "state")) + "," + config + "]");
        const JsonValue want = decided(id, at(expected, id));
        if (got.rfind("error: ", 0) == 0) {
            check(false, id + ": " + got);
            continue;
        }
        const JsonValue answer = compared(parse(got, id), c);
        check(expected.as_object()->count(id) == 1 && want == answer, difference(want, answer, id));
        ++compared_cases;
    }
    check(compared_cases + 1 == expected.as_object()->size(), "every recorded answer belongs to a case");
    const JsonValue shipped = parse(rules.call(kConfig, "client_config", "[{}]"), "client_config");
    check(shipped == at(expected, "shipped-config"), difference(at(expected, "shipped-config"), shipped, "shipped-config"));
}

// docs/ui-configuration.md, "Prompt controls": the LOCKED table, a case for each cell a row can mean, through the key as
// it is pressed: the chord finds its send key, and the send key its ops.
void locked_table(Rules& rules) {
    struct Row {
        const char* row;
        const char* chord;
        const char* text;
        bool held, busy;
        int queued;
        const char* ops;
    };
    const char* const kHold = R"([{"op":"hold"}])";
    const char* const kSend = R"([{"op":"release"}])";
    const char* const kNudge = R"([{"op":"nudge"}])";
    const char* const kTake = R"([{"op":"nudge"},{"op":"take_queue"}])";
    const char* const kFull = R"([{"op":"nudge"},{"op":"interrupt"},{"op":"release"}])";
    const char* const kNudgeSend = R"([{"op":"nudge"},{"op":"release"}])";
    const Row rows[] = {
        {"1 ordinary text: held", "Enter", "a line", false, false, 0, kHold},
        {"1 ordinary text while the AI works: held", "Enter", "a line", false, true, 2, kHold},
        {"1 another message: held with the first", "Enter", "another", true, true, 0, kHold},
        {"2 empty with text held: released", "Enter", "", true, false, 0, kSend},
        {"2 empty with text held, working: released", "Enter", " \n", true, true, 2, kSend},
        {"3 a draft, nothing held, sending or unread: sent normally", "Command+Enter", "a line", false, false, 0, kSend},
        {"3 the same while the AI works: no interrupt", "Command+Enter", "a line", false, true, 0, kSend},
        {"4 text held: released, interrupting", "Command+Enter", "", true, true, 0, kFull},
        {"4 text held with a draft: released, interrupting", "Command+Enter", "more", true, true, 0, kFull},
        {"4 text held, idle", "Command+Enter", "", true, false, 0, kFull},
        {"5 a draft for immediate attention, working", "Command+Shift+Enter", "now", false, true, 0, kFull},
        {"5 with held text, working", "Command+Shift+Enter", "now", true, true, 1, kFull},
        {"5 idle: sent, nothing to interrupt", "Command+Shift+Enter", "now", false, false, 0, kNudgeSend},
        {"6 empty, busy with unread messages: taken", "Enter", "", false, true, 1, kTake},
        {"6 empty, busy, nothing unread: the nudge", "Enter", "", false, true, 0, kNudge},
        {"6 empty, idle: the nudge", "Enter", "", false, false, 0, kNudge},
        {"7 queued on the server, a draft: sent last, woken", "Command+Enter", "more", false, true, 1, kFull},
        {"7 queued on the server, empty: woken", "Command+Enter", "", false, true, 1, kTake},
        {"7 queued on the server, idle: woken", "Command+Enter", "", false, false, 1, kTake},
        {"8 empty, nothing waiting: the nudge", "Command+Enter", "", false, true, 0, kNudge},
        {"8 empty, nothing waiting, idle: the nudge", "Command+Enter", "", false, false, 0, kNudge},
    };
    const std::string config = rules.call(kConfig, "client_config", "[{}]");
    for (const Row& row : rows) {
        const std::string pressed = rules.call(
            kRules, "key_action",
            std::string(R"([{"tab":"ai","active_tab":0,"tab_count":1,"prompt_open":true,"has_status":false,"ui":{"draft":)") +
                detail::json_escape(row.text) + R"(}},{"chord":")" + row.chord + R"("},)" + config + "]");
        const JsonValue actions = parse(pressed.rfind("error: ", 0) == 0 ? "null" : pressed, row.row);
        const auto* list = actions.as_array();
        const std::string key = list != nullptr && list->size() == 1 ? text_of(at(list->front(), "key")) : std::string();
        check(key == row.chord, std::string("the table, row ") + row.row + ": the key gave " + pressed);
        const std::string got = rules.call(
            kRules, "handle",
            std::string(R"(["prompt_key",{"key":")") + key + R"(","text":)" + detail::json_escape(row.text) +
                R"(,"held":)" + (row.held ? "true" : "false") + R"(,"busy":)" + (row.busy ? "true" : "false") +
                R"(,"queued":)" + std::to_string(row.queued) + "}," + config + "]");
        check(got.rfind("error: ", 0) != 0 && parse(got, row.row) == parse(row.ops, "ops"),
              std::string("the table, row ") + row.row + ": " + got);
    }
}

void replace_in(std::vector<ModuleSource>& modules, const std::string& name, const std::string& from, const std::string& to) {
    for (auto& module : modules) {
        if (module.name != "scripts/views/" + name) continue;
        const auto where = module.source.find(from);
        check(where != std::string::npos, "the live edit finds " + from);
        if (where != std::string::npos) module.source.replace(where, from.size(), to);
        return;
    }
    check(false, "the live edit finds " + name);
}

// The owner's goal: a word, a key, a colour and a layout number, each changed in a script while the host runs.
void live_edit(Rules& rules, std::vector<ModuleSource> modules) {
    const auto sheet = [&](const std::string& layer) {
        const std::string config = rules.call(kConfig, "client_config", "[" + layer + "]");
        return rules.call(kRules, "handle", R"(["help",{"platform":"macos"},)" + config + "]");
    };
    const auto has = [](const std::string& where, const std::string& what) { return where.find(what) != std::string::npos; };
    const std::string before = sheet("{}");
    check(has(before, "\"Stop AI\"") && has(before, "\"Command+Escape\"") && has(before, "oklch(0.985 0 0)"),
          "the sheet as shipped");
    replace_in(modules, "window_words.star", "\"Stop AI\"", "\"Halt the AI\"");
    replace_in(modules, "window_config.star", "\"Command+Escape\": \"stop\"", "\"Command+K\": \"stop\"");
    replace_in(modules, "window_help.star", "\"key\": \"oklch(0.985 0 0)\"", "\"key\": \"oklch(0.5 0 0)\"");
    replace_in(modules, "window_help.star", "\"max_columns\": 3", "\"max_columns\": 2");
    rules.load(modules);
    const std::string after = sheet("{}");
    check(has(after, "\"Halt the AI\"") && has(after, "\"Command+K\"") && !has(after, "\"Command+Escape\""),
          "a word and a key changed in the scripts are in the next answer");
    const JsonValue changed = parse(after, "the sheet");
    check(text_of(at(at(changed, "colors"), "key")) == "oklch(0.5 0 0)" &&
              at(at(changed, "layout"), "max_columns") == JsonValue(std::int64_t{2}),
          "a colour and a layout number changed in the scripts are in the next answer");
    const std::string layered = sheet(R"({"command_help":{"/stop":"Hold on"},"help":{"layout":{"max_columns":1}}})");
    check(has(layered, "\"Hold on\"") && at(at(parse(layered, "the sheet"), "layout"), "max_columns") == JsonValue(std::int64_t{1}),
          "the person's layer lies over the scripts");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "usage: %s <repo> [--record]\n", argv[0]);
        return 2;
    }
    try {
        const std::string repo = argv[1];
        if (argc > 2 && std::string(argv[2]) == "--record") return record(repo);
        Rules rules;
        const auto modules = rule_modules(repo);
        rules.load(modules);
        compare_with_v1(rules, repo);
        locked_table(rules);
        live_edit(rules, modules);
        // What a typed letter costs, in the log: the window asks for every key press no element took.
        const std::string typed = rules.call(
            kRules, "event",
            R"([{"window":{"platform":"linux"},"tabs":{"tabs":[{"id":"1","kind":"ai"}],"selected":"1"},"session":{"id":"3"}},)"
            R"({"kind":"key","chord":"A","repeat":false},{}])");
        check(typed == "[]", "a typed letter is nobody's binding: " + typed);
        const std::string backspace = rules.call(
            kRules, "event",
            R"([{"window":{"platform":"linux"},"tabs":{"tabs":[{"id":"1","kind":"ai"}],"selected":"1"},"session":{"id":"3"}},)"
            R"({"kind":"key","chord":"Command+Backspace","repeat":false},{}])");
        check(backspace == R"([{"do":"clear_composer"}])", "Command-Backspace clears the composer: " + backspace);
        const std::string deleted = rules.call(
            kRules, "event",
            R"([{"window":{"platform":"linux"},"tabs":{"tabs":[{"id":"1","kind":"ai"}],"selected":"1"},"session":{"id":"3"}},)"
            R"({"kind":"key","chord":"Command+Delete","repeat":false},{}])");
        check(deleted == R"([{"do":"clear_composer"}])", "Command-Delete clears the composer: " + deleted);
        std::printf("a typed letter took %llu steps, %llu us\n", static_cast<unsigned long long>(rules.last().steps),
                    static_cast<unsigned long long>(rules.last().duration_us));
        // The one call that names every key, with a long map of a person's own.
        std::string map;
        for (const char* held : {"Command+Option+", "Command+Option+Shift+", "Control+Shift+", "Command+Control+"}) {
            for (char key = 'A'; key <= 'Z'; ++key) {
                map += (map.empty() ? "\"" : ",\"") + std::string(held) + key + "\":\"tab_1\"";
            }
        }
        const std::string named = rules.call(kRules, "key_chords", R"([{"window_keys":{)" + map + R"(}},"linux"])");
        check(named.rfind("error: ", 0) != 0, "the keys are named with a long map: " + named.substr(0, 200));
        std::printf("naming the keys of a long map took %llu steps\n", static_cast<unsigned long long>(rules.last().steps));
        // A rule must answer inside the budget a call has (EvalLimits::max_steps), with room for a longer catalog.
        std::printf("the longest answer took %llu steps\n", static_cast<unsigned long long>(rules.most_steps()));
        check(rules.most_steps() < EvalLimits{}.max_steps / 2, "an answer takes less than half its budget");
    } catch (const std::exception& e) {
        std::fprintf(stderr, "FAILED: %s\n", e.what());
        return 1;
    }
    std::printf("window rules: %d checks, %d failed\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
