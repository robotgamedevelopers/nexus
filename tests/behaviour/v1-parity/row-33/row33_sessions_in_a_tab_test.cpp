// v1 parity, PORTS row 33: sessions in a tab (v1.0.18-1.0.23; PRs #934 #940 #941 #942 #944 #985 #996 #1003 #1011
// #1021 #1022 #1024 #1027 #1029 #1047 #1049, as main 01058c7a has them).
//
// A data-driven acceptance test: every case is in tests/fixtures/v1-parity/row-33/*.json (README.md there cites the v1
// source of each). Each fixture file names its drive, a Starlark module and function of v2's game layer; the test loads
// the views bundle with that module, calls the function with each case's args and compares the answer with the case's
// expect (a subset match: every key the fixture names must be there and equal; keys it does not name are free). A walk
// fixture threads `state` from each step's answer into the next step, the row's done check.
//
// Where v2 lacks the module or function the case fails with the call's error: that is the point of this test today.
// To port the row, make each drive answer; if v2 puts a function elsewhere, change the fixture's `drive` and never its
// expect.
//
// No clock, sockets or network: the views host evaluates pure Starlark.

#include "views_host.h"
#include "../common/v1_check.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::views;
using detail::JsonArray;
using detail::JsonObject;
using detail::JsonValue;
namespace fs = std::filesystem;

// The checks are counted by v1p (../common/v1_check.h); a Tally only threads the call sites through.
struct Tally {};

bool read_file(const fs::path& path, std::string& out) {
    std::ifstream in(path, std::ios::in | std::ios::binary);
    if (!in.is_open()) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

const JsonValue* member(const JsonValue& v, const std::string& key) {
    const JsonObject* o = v.as_object();
    if (!o) return nullptr;
    const auto it = o->find(key);
    return it == o->end() ? nullptr : &it->second;
}

bool is_number(const JsonValue& v) { return v.is_int() || v.is_double(); }

double number(const JsonValue& v) {
    if (const auto* i = std::get_if<int64_t>(&v.data)) return static_cast<double>(*i);
    if (const auto* d = std::get_if<double>(&v.data)) return *d;
    return 0;
}

// Whether `actual` holds everything `expected` says, at `path`; the first difference in `why`.
bool holds(const JsonValue& expected, const JsonValue& actual, const std::string& path, std::string& why) {
    if (const JsonObject* eo = expected.as_object()) {
        const JsonObject* ao = actual.as_object();
        if (!ao) {
            why = path + ": expected an object, got " + detail::json_dump(actual);
            return false;
        }
        for (const auto& [key, value] : *eo) {
            const auto it = ao->find(key);
            if (it == ao->end()) {
                if (value.is_null()) continue;     // a missing key reads as null
                why = path + "." + key + ": missing (expected " + detail::json_dump(value) + ")";
                return false;
            }
            if (!holds(value, it->second, path + "." + key, why)) return false;
        }
        return true;
    }
    if (const JsonArray* ea = expected.as_array()) {
        const JsonArray* aa = actual.as_array();
        if (!aa || aa->size() != ea->size()) {
            why = path + ": expected " + detail::json_dump(expected) + ", got " + detail::json_dump(actual);
            return false;
        }
        for (std::size_t i = 0; i < ea->size(); ++i)
            if (!holds((*ea)[i], (*aa)[i], path + "[" + std::to_string(i) + "]", why)) return false;
        return true;
    }
    if (is_number(expected) && is_number(actual)) {
        if (std::fabs(number(expected) - number(actual)) < 1e-9) return true;
    } else if (expected == actual) {
        return true;
    }
    why = path + ": expected " + detail::json_dump(expected) + ", got " + detail::json_dump(actual);
    return false;
}

// One counted check; its case is <file>:<id's first word>.
void fail(Tally&, const std::string& file, const std::string& id, const std::string& why) {
    v1p::Case kase(file + ":" + id.substr(0, id.find(' ')));
    CHECK_V1(false, file + " " + id + ": " + why);
}

void pass(Tally&, const std::string& file, const std::string& id) {
    v1p::Case kase(file + ":" + id.substr(0, id.find(' ')));
    CHECK_V1(true, file + " " + id);
    std::cout << "ok   " << file << " " << id << "\n";
}

// The views bundle with `module` in it, or the reason there is none.
bool load(ViewsHost& host, const std::string& root, const std::string& module, std::string& why) {
    std::vector<std::string> extra;
    const auto defaults = ViewsHost::default_module_paths(true);
    if (std::find(defaults.begin(), defaults.end(), module) == defaults.end()) {
        if (!fs::exists(fs::path(root) / module)) {
            why = "v2 has no " + module;
            return false;
        }
        extra.push_back(module);
    }
    const CompileReport rep = host.load_from_directory(root, true, extra);
    if (!rep.ok) why = "views bundle with " + module + " does not load: " + rep.error;
    return rep.ok;
}

bool call(const ViewsHost& host, const std::string& module, const std::string& fn, const JsonValue& args,
          JsonValue& out, std::string& why) {
    const CallOutcome r = host.call(module, fn, detail::json_dump(args));
    if (!r.ok) {
        why = module + " " + fn + ": " + r.error;
        return false;
    }
    std::string err;
    if (!detail::parse_json(r.result_json, out, err)) {
        why = module + " " + fn + " answered unreadable JSON (" + err + "): " + r.result_json;
        return false;
    }
    return true;
}

void run_cases(const ViewsHost* host, const std::string& load_error, const std::string& file, const JsonValue& doc,
               const std::string& module, const std::string& fn, Tally& t) {
    const JsonValue* cases = member(doc, "cases");
    SETUP(cases && cases->as_array(), file + ": fixture has no cases");
    for (const JsonValue& c : *cases->as_array()) {
        const std::string id = member(c, "id") ? member(c, "id")->as_string_or("?") : "?";
        const JsonValue* args = member(c, "args");
        const JsonValue* expect = member(c, "expect");
        SETUP(args && expect, file + " " + id + ": case lacks args or expect");
        if (!host) {
            fail(t, file, id, load_error);
            continue;
        }
        JsonValue got;
        std::string why;
        if (!call(*host, module, fn, *args, got, why) || !holds(*expect, got, "result", why)) {
            fail(t, file, id, why);
            continue;
        }
        pass(t, file, id);
    }
}

// The walk: each step's state is the one the step before answered. It stops at the first step that fails, since every
// later step stands on it; those count as failed too.
void run_walk(const ViewsHost* host, const std::string& load_error, const std::string& file, const JsonValue& doc,
              const std::string& module, const std::string& fn, Tally& t) {
    const JsonValue* initial = member(doc, "initial");
    const JsonValue* steps = member(doc, "steps");
    SETUP(initial && steps && steps->as_array(), file + ": walk fixture lacks initial or steps");
    JsonValue state = *initial;
    const auto& list = *steps->as_array();
    for (std::size_t i = 0; i < list.size(); ++i) {
        const std::string id = "step-" + std::to_string(i + 1);
        const JsonValue* event = member(list[i], "event");
        const JsonValue* expect = member(list[i], "expect");
        std::string why;
        JsonValue got;
        SETUP(event && expect, file + " " + id + ": step lacks event or expect");
        bool ok = host != nullptr;
        if (!ok) why = load_error;
        if (ok) ok = call(*host, module, fn, JsonValue(JsonArray{state, *event}), got, why);
        if (ok && (!member(got, "state") || !member(got, "effects"))) {
            ok = false;
            why = fn + " must answer {state, effects}, got " + detail::json_dump(got);
        }
        if (ok) ok = holds(*expect, got, "answer", why);
        if (!ok) {
            fail(t, file, id + " " + (event ? detail::json_dump(*event) : std::string()), why);
            for (std::size_t j = i + 1; j < list.size(); ++j)
                fail(t, file, "step-" + std::to_string(j + 1), "not reached (step " + std::to_string(i + 1) + " failed)");
            return;
        }
        pass(t, file, id + " " + detail::json_dump(*event));
        state = *member(got, "state");
    }
}

} // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row33_sessions_in_a_tab");
    // Sessions in a tab are not v1s (row 4.4).
    static const char kWhy[] = "sessions in a tab are not v1s";
    const std::map<std::string, std::string> kExpectedFail = {
        {"clean_step.json:made-clean", kWhy},
        {"clean_step.json:ai-notice-tool-keep", kWhy},
        {"clean_step.json:person-dirties", kWhy},
        {"clean_step.json:bus-dirties", kWhy},
        {"clean_step.json:queue-dirties", kWhy},
        {"clean_step.json:clear-dirties", kWhy},
        {"clean_step.json:load-dirties", kWhy},
        {"clean_step.json:later-info-cannot-set", kWhy},
        {"clean_step.json:later-info-keeps", kWhy},
        {"clean_step.json:stays-dirty", kWhy},
        {"clean_view.json:server-clean", kWhy},
        {"clean_view.json:opening-and-answer-clean", kWhy},
        {"clean_view.json:opening-queued-clean", kWhy},
        {"clean_view.json:person-after-opening-dirty", kWhy},
        {"clean_view.json:opening-second-is-dirty", kWhy},
        {"clean_view.json:tail-not-from-start", kWhy},
        {"clean_view.json:no-opening-word", kWhy},
        {"close_key.json:new-page-closes-at-once", kWhy},
        {"close_key.json:clean-archives-unasked", kWhy},
        {"close_key.json:draft-asks", kWhy},
        {"close_key.json:held-asks", kWhy},
        {"close_key.json:queue-asks", kWhy},
        {"close_key.json:server-dirty-asks", kWhy},
        {"close_key.json:flag-off-asks", kWhy},
        {"close_key.json:unnamed-title", kWhy},
        {"close_key.json:menu-lit-row-archived", kWhy},
        {"close_key.json:no-session-problem", kWhy},
        {"close_key.json:last-session-clean-clears", kWhy},
        {"close_key.json:last-session-dirty-asks-clear", kWhy},
        {"close_key.json:no-live-session-closes-tab", kWhy},
        {"close_key.json:closable-last-session-closes-tab", kWhy},
        {"keys.json:cmd-w-ai-archives", kWhy},
        {"name_command.json:names", kWhy},
        {"name_command.json:names-trimmed", kWhy},
        {"name_command.json:clear", kWhy},
        {"name_command.json:bare-answers-name", kWhy},
        {"name_command.json:bare-unnamed", kWhy},
        {"name_command.json:bare-opening-is-no-name", kWhy},
        {"name_command.json:bare-escapes-markdown", kWhy},
        {"name_command.json:bare-default-words", kWhy},
        {"name_command.json:case-sensitive-not-a-command", kWhy},
        {"new_session.json:makes-one", kWhy},
        {"new_session.json:primary-refused", kWhy},
        {"new_session.json:no-shown-refused", kWhy},
        {"new_session.json:second-press-silent", kWhy},
        {"new_session.json:limit-refused", kWhy},
        {"new_session.json:fifteen-open-makes", kWhy},
        {"session_label.json:own-name-first", kWhy},
        {"session_label.json:harness-name-next", kWhy},
        {"session_label.json:prompt-name-next", kWhy},
        {"session_label.json:opening-prompt-names-nothing", kWhy},
        {"session_label.json:fallback-skips-opening-and-slash", kWhy},
        {"session_label.json:opening-only-skipped-at-transcript-start", kWhy},
        {"session_label.json:no-opening-word-keeps-prompt-name", kWhy},
        {"session_label.json:unnamed-word", kWhy},
        {"session_menu.json:open-down-one-step", kWhy},
        {"session_menu.json:open-up-wraps-to-bottom", kWhy},
        {"session_menu.json:open-down-two-rows-wraps", kWhy},
        {"session_menu.json:open-one-row-lights-it", kWhy},
        {"session_menu.json:no-rows-no-menu", kWhy},
        {"session_menu.json:none-shown-down-top", kWhy},
        {"session_menu.json:none-shown-up-bottom", kWhy},
        {"session_menu.json:open-cmd-down-wraps", kWhy},
        {"session_menu.json:open-down-wraps", kWhy},
        {"session_menu.json:open-up-wraps", kWhy},
        {"session_menu.json:no-wrap-stops-at-end", kWhy},
        {"session_menu.json:enter-picks", kWhy},
        {"session_menu.json:command-enter-picks", kWhy},
        {"session_menu.json:escape-closes-nothing-picked", kWhy},
        {"session_menu.json:command-escape-closes", kWhy},
        {"session_menu.json:other-key-is-modal", kWhy},
        {"session_menu.json:cmd-n-passes", kWhy},
        {"session_menu.json:cmd-w-passes-on-lit-row", kWhy},
        {"session_rows.json:newest-first-shown-marked", kWhy},
        {"session_rows.json:primary-has-none", kWhy},
        {"session_rows.json:no-ai-has-none", kWhy},
        {"short_name.json:first-non-blank-line", kWhy},
        {"short_name.json:blank-is-empty", kWhy},
        {"short_name.json:exactly-48-no-cut", kWhy},
        {"short_name.json:49-cut-with-ellipsis", kWhy},
        {"short_name.json:60-cut", kWhy},
        {"short_name.json:utf8-counts-characters", kWhy},
        {"walk.json:step-1", kWhy},
        {"walk.json:step-2", kWhy},
        {"walk.json:step-3", kWhy},
        {"walk.json:step-4", kWhy},
        {"walk.json:step-5", kWhy},
        {"walk.json:step-6", kWhy},
        {"walk.json:step-7", kWhy},
        {"walk.json:step-8", kWhy},
        {"walk.json:step-9", kWhy},
        {"walk.json:step-10", kWhy},
        {"walk.json:step-11", kWhy},
        {"walk.json:step-12", kWhy},
        {"walk.json:step-13", kWhy},
        {"walk.json:step-14", kWhy},
        {"walk.json:step-15", kWhy},
        {"walk.json:step-16", kWhy},
        {"walk.json:step-17", kWhy},
    };
    v1p::expected_fail(kExpectedFail);
    std::string root;
    std::string fixtures;
    for (int i = 1; i + 1 < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--root") root = argv[i + 1];
        if (a == "--fixtures") fixtures = argv[i + 1];
    }
    SETUP(!root.empty(), "usage: v1_parity_row33_test --root <repo root> [--fixtures <dir>]");
    if (fixtures.empty()) fixtures = (fs::path(root) / "tests/fixtures/v1-parity/row-33").string();

    std::vector<fs::path> files;
    for (const auto& entry : fs::directory_iterator(fixtures))
        if (entry.is_regular_file() && entry.path().extension() == ".json") files.push_back(entry.path());
    std::sort(files.begin(), files.end());
    SETUP(!files.empty(), "no fixtures in " + fixtures);

    Tally total;
    for (const fs::path& path : files) {
        const std::string file = path.filename().string();
        std::string text;
        JsonValue doc;
        std::string err;
        SETUP(read_file(path, text) && detail::parse_json(text, doc, err), file + ": unreadable fixture: " + err);
        const JsonValue* drive = member(doc, "drive");
        const std::string module = drive && member(*drive, "module") ? member(*drive, "module")->as_string_or("") : "";
        const std::string fn = drive && member(*drive, "fn") ? member(*drive, "fn")->as_string_or("") : "";
        SETUP(!module.empty() && !fn.empty(), file + ": fixture has no drive {module, fn}");
        ViewsHost host;
        std::string load_error;
        const bool loaded = load(host, root, module, load_error);
        const ViewsHost* live = loaded ? &host : nullptr;
        const JsonValue* kind = member(doc, "kind");
        if (kind && kind->as_string_or("") == "walk")
            run_walk(live, load_error, file, doc, module, fn, total);
        else
            run_cases(live, load_error, file, doc, module, fn, total);
    }

    return v1p::finish();
}
