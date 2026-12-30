// v1 parity, PORTS row 34: Load (Command-L and /load, one selector headed "Load Session") and the archive question
// ("Archive <session name>?", Enter and Escape, no buttons, the selection sound), driven against v2's homes:
//   S3   scripts/views/workspace.star (the window's command table and key dispatcher, through the views host), and
//   A9   app/bus BusEngine (the server's sessions: a load brings an archived session back under its own id).
// Expected values: tests/fixtures/v1-parity/row-34/cases.json, each from v1 main 01058c7a (README.md there cites the
// lines). This test is written before the port and is EXPECTED TO FAIL on v2 today: it names each missing piece as
// MISSING and each wrong answer as FAIL (each a failed check of its case, common/v1_check.h), and passes only when
// every case answers as v1 did.
//
// The v2 entry points it drives. Two exist (dispatch_key, build_command_palette); the rest are the port's to add, and
// are named in one place here (kWorkspace and the calls below), so a port that names them otherwise changes only these:
//   dispatch_key(chord, tab_kind, mac_mode, repeat) -> {"handled", "intent", ...}               (exists)
//   build_command_palette(surfaces, query)           -> [{"id","title","shortcut","handler_intent",...}] (exists)
//   dispatch_prompt(text, key, tab_kind, primary)    -> {"op": "load"|"notice"|"prompt", "intent", "text",
//                                                        "sent_to_ai", "keep_draft"}
//   load_selector(ui, config)                        -> {"items": [{"text","action","selected"}], "keys": {chord: op}}
//   modal_spec(id, fields, config)                   -> {"ok", "error", "title", "lines", "buttons", "action",
//                                                        "accept_cue", "open_cue", "cancel_cue", "own_cue", "title_align"}
//   modal_key(id, input)                             -> {"answer": "yes"|"no"|"none", "cue": "select"|"cancel"|""}
//   BusEngine::load_session(std::uint64_t id)        -> Status
// No real time, sockets or network: the bus runs on MemoryStoreBackend and ManualClock.

#include "bus.h"
#include "views_host.h"
#include "../common/v1_check.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#ifndef NEXUS_ROW34_REPO_ROOT
#define NEXUS_ROW34_REPO_ROOT "."
#endif

namespace {

namespace views = nexus::views;
namespace json = nexus::views::detail;
namespace bus = nexus::app::bus;

const char* const kWorkspace = "scripts/views/workspace.star";

// Each fixture id is a case of its own, one check each.
void pass(const std::string& id) {
    v1p::Case c(id);
    CHECK_V1(true, id);
}
void fail(const std::string& id, const std::string& why) {
    v1p::Case c(id);
    CHECK_V1(false, why);
}
void missing(const std::string& id, const std::string& what) {
    v1p::Case c(id);
    CHECK_V1(false, "MISSING: " + what);
}

const json::JsonValue& member(const json::JsonValue& v, const std::string& key) {
    static const json::JsonValue kNull;
    const auto* o = v.as_object();
    if (o == nullptr) return kNull;
    const auto it = o->find(key);
    return it == o->end() ? kNull : it->second;
}
bool has(const json::JsonValue& v, const std::string& key) {
    const auto* o = v.as_object();
    return o != nullptr && o->count(key) != 0;
}
std::string str(const json::JsonValue& v) { return v.as_string_or(""); }
std::string dump(const json::JsonValue& v) { return json::json_dump(v); }

// One call into the views host: the parsed result, or why it could not be made (a function v2 lacks says so).
struct Call {
    bool ok = false;
    json::JsonValue result;
    std::string error;
};

Call call(const views::ViewsHost& host, const char* fn, const json::JsonValue& args) {
    Call out;
    const views::CallOutcome r = host.call(kWorkspace, fn, dump(args));
    if (!r.ok) {
        out.error = r.error;  // a function v2 does not define yet, or one that failed: the error says which
        return out;
    }
    std::string err;
    if (!json::parse_json(r.result_json, out.result, err)) {
        out.error = "unparsable result: " + err;
        return out;
    }
    out.ok = true;
    return out;
}

json::JsonValue arr(std::vector<json::JsonValue> items) { return json::JsonValue(json::JsonArray(std::move(items))); }
json::JsonValue s(const std::string& v) { return json::JsonValue(v); }
json::JsonValue b(bool v) { return json::JsonValue(v); }

// ---- S3: keys ----------------------------------------------------------------------------------------------------

std::string commandLIntent(const views::ViewsHost& host) {
    const Call r = call(host, "dispatch_key", arr({s("Command+L"), s("ai"), b(true), b(false)}));
    return r.ok ? str(member(r.result, "intent")) : std::string();
}

void keys(const views::ViewsHost& host, const json::JsonValue& cases) {
    for (const auto& c : *cases.as_array()) {
        const std::string id = str(member(c, "id"));
        const bool mac = has(c, "mac_mode") ? member(c, "mac_mode").as_bool_or(true) : true;
        const Call r = call(host, "dispatch_key",
                            arr({member(c, "chord"), member(c, "tab_kind"), b(mac), member(c, "repeat")}));
        if (!r.ok) { missing(id, "dispatch_key: " + r.error); continue; }
        const auto& want = member(c, "expect");
        const bool handled = member(r.result, "handled").as_bool_or(false);
        if (handled != member(want, "handled").as_bool_or(false)) {
            fail(id, str(member(c, "chord")) + " on a " + str(member(c, "tab_kind")) + " tab: handled " +
                         (handled ? "true" : "false") + ", v1 " + dump(want) + " (got " + dump(r.result) + ")");
            continue;
        }
        if (handled && str(member(r.result, "intent")) != str(member(want, "intent"))) {
            fail(id, "intent \"" + str(member(r.result, "intent")) + "\", v1 \"" + str(member(want, "intent")) + "\"");
            continue;
        }
        pass(id);
    }
}

void helpRow(const views::ViewsHost& host, const json::JsonValue& row) {
    const std::string id = str(member(row, "id"));
    const Call r = call(host, "build_command_palette", arr({arr({}), s("")}));
    if (!r.ok) { missing(id, "build_command_palette: " + r.error); return; }
    for (const auto& cmd : *r.result.as_array()) {
        if (str(member(cmd, "shortcut")) != str(member(row, "shortcut"))) continue;
        if (str(member(cmd, "handler_intent")) != str(member(row, "intent")) ||
            str(member(cmd, "title")) != str(member(row, "title"))) {
            fail(id, "the Command-L row is " + dump(cmd) + ", v1 \"" + str(member(row, "title")) + "\" running " +
                         str(member(row, "intent")));
            return;
        }
        pass(id);
        return;
    }
    missing(id, "the command table has no Command-L row (\"Load session\", archived_sessions)");
}

// ---- S3: /load in the prompt -------------------------------------------------------------------------------------

void prompt(const views::ViewsHost& host, const json::JsonValue& cases) {
    const std::string commandL = commandLIntent(host);
    for (const auto& c : *cases.as_array()) {
        const std::string id = str(member(c, "id"));
        const Call r = call(host, "dispatch_prompt",
                            arr({member(c, "text"), member(c, "key"), member(c, "tab_kind"), member(c, "primary")}));
        if (!r.ok) { missing(id, "dispatch_prompt (the prompt's window commands): " + r.error); continue; }
        const auto& want = member(c, "expect");
        std::string why;
        if (str(member(r.result, "op")) != str(member(want, "op")))
            why = "op \"" + str(member(r.result, "op")) + "\", v1 \"" + str(member(want, "op")) + "\"";
        else if (str(member(want, "op")) == "load" && str(member(r.result, "intent")) != str(member(want, "intent")))
            why = "intent \"" + str(member(r.result, "intent")) + "\", v1 \"" + str(member(want, "intent")) + "\"";
        else if (str(member(want, "op")) == "load" && str(member(r.result, "intent")) != commandL)
            why = "/load runs \"" + str(member(r.result, "intent")) + "\" but Command-L runs \"" + commandL +
                  "\": v1 opens the same selector for both";
        else if (has(want, "text") && str(member(r.result, "text")) != str(member(want, "text")))
            why = "line \"" + str(member(r.result, "text")) + "\", v1 \"" + str(member(want, "text")) + "\"";
        else if (member(r.result, "sent_to_ai").as_bool_or(true) != member(want, "sent_to_ai").as_bool_or(false))
            why = "sent_to_ai " + dump(member(r.result, "sent_to_ai")) + ", v1 " + dump(member(want, "sent_to_ai"));
        else if (has(want, "keep_draft") &&
                 member(r.result, "keep_draft").as_bool_or(!member(want, "keep_draft").as_bool_or(false)) !=
                     member(want, "keep_draft").as_bool_or(false))
            why = "keep_draft " + dump(member(r.result, "keep_draft")) + ", v1 " + dump(member(want, "keep_draft"));
        if (why.empty()) pass(id);
        else fail(id, "\"" + str(member(c, "text")) + "\" + " + str(member(c, "key")) + ": " + why);
    }
}

// ---- A11/S3: the Load selector -----------------------------------------------------------------------------------

bool sameItems(const json::JsonValue& got, const json::JsonValue& want, std::string& why) {
    const auto* g = got.as_array();
    const auto* w = want.as_array();
    if (g == nullptr || w == nullptr || g->size() != w->size()) {
        why = "items " + dump(got) + ", v1 " + dump(want);
        return false;
    }
    for (std::size_t i = 0; i < w->size(); ++i) {
        const auto& gi = (*g)[i];
        const auto& wi = (*w)[i];
        if (str(member(gi, "text")) != str(member(wi, "text")) || str(member(gi, "action")) != str(member(wi, "action")) ||
            member(gi, "selected").as_bool_or(false) != member(wi, "selected").as_bool_or(false)) {
            why = "row " + std::to_string(i) + " is " + dump(gi) + ", v1 " + dump(wi);
            return false;
        }
    }
    return true;
}

void selector(const views::ViewsHost& host, const json::JsonValue& cases, const json::JsonValue& neverBinds) {
    for (const auto& c : *cases.as_array()) {
        const std::string id = str(member(c, "id"));
        const Call r = call(host, "load_selector", arr({member(c, "ui"), member(c, "config")}));
        if (!r.ok) { missing(id, "load_selector (Load as the standard selector): " + r.error); continue; }
        const auto& want = member(c, "expect");
        std::string why;
        if (!sameItems(member(r.result, "items"), member(want, "items"), why)) {
            fail(id, str(member(c, "note")) + ": " + why);
            continue;
        }
        if (member(r.result, "keys") != member(want, "keys")) {
            fail(id, str(member(c, "note")) + ": keys " + dump(member(r.result, "keys")) + ", v1 " +
                         dump(member(want, "keys")));
            continue;
        }
        for (const auto& chord : *neverBinds.as_array())
            if (has(member(r.result, "keys"), str(chord))) why = str(chord) + " is bound while Load shows";
        if (!why.empty()) { fail(id, why); continue; }
        pass(id);
    }
}

// ---- A11: the archive question -----------------------------------------------------------------------------------

void modal(const views::ViewsHost& host, const json::JsonValue& cases) {
    for (const auto& c : *cases.as_array()) {
        const std::string id = str(member(c, "id"));
        const Call r = call(host, "modal_spec", arr({member(c, "modal"), member(c, "fields"), member(c, "config")}));
        if (!r.ok) { missing(id, "modal_spec (the declared archive_session modal): " + r.error); continue; }
        const auto& want = member(c, "expect");
        const bool ok = member(r.result, "ok").as_bool_or(false);
        if (ok != member(want, "ok").as_bool_or(false)) {
            fail(id, "ok " + std::string(ok ? "true" : "false") + ", v1 " + dump(want) + " (got " + dump(r.result) + ")");
            continue;
        }
        std::string why;
        for (const auto& [key, value] : *want.as_object()) {
            if (key == "ok") continue;
            const auto& got = member(r.result, key);
            // No buttons: an absent list is none.
            if (key == "buttons" && (got.is_null() || (got.is_array() && got.as_array()->empty())) &&
                value.as_array()->empty())
                continue;
            if (got != value) {
                why = key + " " + dump(got) + ", v1 " + dump(value);
                break;
            }
        }
        if (why.empty()) pass(id);
        else fail(id, why);
    }
}

void modalKeys(const views::ViewsHost& host, const json::JsonValue& cases) {
    for (const auto& c : *cases.as_array()) {
        const std::string id = str(member(c, "id"));
        const Call r = call(host, "modal_key", arr({member(c, "modal"), member(c, "input")}));
        if (!r.ok) { missing(id, "modal_key (Enter answers, Escape backs out): " + r.error); continue; }
        const auto& want = member(c, "expect");
        if (str(member(r.result, "answer")) != str(member(want, "answer")) ||
            str(member(r.result, "cue")) != str(member(want, "cue"))) {
            fail(id, str(member(c, "input")) + " on the archive question: " + dump(r.result) + ", v1 " + dump(want));
            continue;
        }
        pass(id);
    }
}

// ---- A9: a load brings the archived session back -----------------------------------------------------------------

template <class T, class = void>
struct HasLoadSession : std::false_type {};
template <class T>
struct HasLoadSession<T, std::void_t<decltype(std::declval<T&>().load_session(std::uint64_t{}))>> : std::true_type {};

template <class Engine>
bus::Status loadSession(Engine& engine, std::uint64_t id) {
    if constexpr (HasLoadSession<Engine>::value) return engine.load_session(id);
    else return bus::Status::Refused("missing", "v2 BusEngine has no load_session");
}

void loads(const json::JsonValue& cases) {
    for (const auto& c : *cases.as_array()) {
        const std::string id = str(member(c, "id"));
        if (!HasLoadSession<bus::BusEngine>::value) {
            missing(id, "BusEngine has no load_session: archiving is one way in v2 (bus.h, AppBus.tla "
                        "ArchivedStaysArchived), so nothing brings an archived session back into its tab");
            continue;
        }
        bus::MemoryStoreBackend store;
        bus::ManualClock clock(1'796'000'000'000ull);
        bus::BuiltinSecretScanner scanner;
        bus::NullWakeSink sink;
        bus::BusEngine engine(store, clock, scanner, sink);
        SETUP(engine.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok && engine.add_ai("rowan").ok,
              id + ": init_home or add_ai refused");
        std::map<std::string, std::uint64_t> ids;
        bool setup = true;
        for (const auto& label : *member(c, "sessions").as_array()) {
            std::uint64_t sid = 0;
            setup = setup && engine.open_session("rowan", sid, str(label)).ok;
            ids[str(label)] = sid;
        }
        if (!member(c, "archive").is_null()) setup = setup && engine.archive_session(ids[str(member(c, "archive"))]).ok;
        SETUP(setup, id + ": open_session or archive_session refused");
        const std::string target = str(member(c, "load"));
        const std::uint64_t sid = ids.count(target) ? ids[target] : 9'999'999ull;
        const auto before = engine.snapshot().sessions.size();
        const bus::Status st = loadSession(engine, sid);
        const auto& want = member(c, "expect");
        if (st.ok != member(want, "ok").as_bool_or(false)) {
            fail(id, str(member(c, "note")) + ": load " + (st.ok ? "accepted" : "refused (" + st.message + ")") +
                         ", v1 " + (member(want, "ok").as_bool_or(false) ? "accepts" : "refuses"));
            continue;
        }
        const auto after = engine.snapshot();
        std::string why;
        if (after.sessions.size() != before) why = "a load made or dropped a session record: the same id comes back";
        if (why.empty() && has(want, "live_ids_by_creation")) {
            std::vector<std::string> live;
            for (const auto& [label, num] : ids)
                for (const auto& sess : after.sessions)
                    if (sess.id == num && !sess.archived) live.push_back(label);
            std::vector<std::pair<std::uint64_t, std::string>> ordered;
            for (const auto& label : live) ordered.push_back({ids[label], label});
            std::sort(ordered.begin(), ordered.end());
            std::vector<std::string> got;
            for (const auto& o : ordered) got.push_back(o.second);
            std::vector<std::string> wantLive;
            for (const auto& l : *member(want, "live_ids_by_creation").as_array()) wantLive.push_back(str(l));
            if (got != wantLive) {
                why = "live sessions by creation:";
                for (const auto& g : got) why += " " + g;
                why += "; v1:";
                for (const auto& w : wantLive) why += " " + w;
            }
        }
        if (why.empty()) pass(id);
        else fail(id, str(member(c, "note")) + ": " + why);
    }
}

bool readFile(const std::string& path, std::string& out) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    out = ss.str();
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_row34_load_archive");
    // Load and the archive question are not v1s (row 4.15).
    v1p::expected_fail({
        {"K1", "load and the archive question are not v1s"},
        {"K5", "load and the archive question are not v1s"},
        {"H1", "load and the archive question are not v1s"},
        {"P1", "load and the archive question are not v1s"},
        {"P2", "load and the archive question are not v1s"},
        {"P3", "load and the archive question are not v1s"},
        {"P4", "load and the archive question are not v1s"},
        {"P5", "load and the archive question are not v1s"},
        {"P6", "load and the archive question are not v1s"},
        {"L1", "load and the archive question are not v1s"},
        {"L2", "load and the archive question are not v1s"},
        {"L3", "load and the archive question are not v1s"},
        {"L4", "load and the archive question are not v1s"},
        {"L5", "load and the archive question are not v1s"},
        {"L6", "load and the archive question are not v1s"},
        {"L7", "load and the archive question are not v1s"},
        {"L8", "load and the archive question are not v1s"},
        {"L9", "load and the archive question are not v1s"},
        {"L10", "load and the archive question are not v1s"},
        {"A1", "load and the archive question are not v1s"},
        {"A2", "load and the archive question are not v1s"},
        {"A3", "load and the archive question are not v1s"},
        {"M1", "load and the archive question are not v1s"},
        {"M2", "load and the archive question are not v1s"},
        {"M3", "load and the archive question are not v1s"},
        {"M4", "load and the archive question are not v1s"},
        {"M5", "load and the archive question are not v1s"},
        {"M6", "load and the archive question are not v1s"},
        {"M7", "load and the archive question are not v1s"},
        {"B1", "load and the archive question are not v1s"},
        {"B2", "load and the archive question are not v1s"},
        {"B3", "load and the archive question are not v1s"},
    });
    std::string root = NEXUS_ROW34_REPO_ROOT;
    for (int i = 1; i + 1 < argc; ++i)
        if (std::string(argv[i]) == "--root") root = argv[i + 1];

    std::string text;
    const std::string fixture = root + "/tests/fixtures/v1-parity/row-34/cases.json";
    SETUP(readFile(fixture, text), "cannot read " + fixture);
    json::JsonValue cases;
    std::string err;
    SETUP(json::parse_json(text, cases, err), fixture + ": " + err);

    {  // the views host, torn down before finish()
    views::ViewsHost host;
    const views::CompileReport rep = host.load_from_directory(root, false);
    SETUP(rep.ok, "the views host could not load v2's window modules: " + rep.error);

    keys(host, member(cases, "keys"));
    helpRow(host, member(cases, "help_row"));
    prompt(host, member(cases, "prompt"));
    selector(host, member(cases, "selector"), member(cases, "selector_never_binds"));
    modal(host, member(cases, "modal"));
    modalKeys(host, member(cases, "modal_keys"));
    loads(member(cases, "load_session"));
    }

    return v1p::finish();
}
