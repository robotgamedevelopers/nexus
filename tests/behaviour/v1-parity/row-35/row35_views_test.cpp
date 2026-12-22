// v1 parity, PORTS row 35 (window half): the slash-command table, as v1 main 01058c7a's window policy answers it,
// driven against v2's home for it, scripts/views (PORTS row 35: "Implement the slash-command table in scripts/views";
// roadmap v2-one-commands, S3). Fixtures: tests/fixtures/v1-parity/row-35/ (README.md cites each case's v1 source).
//
// What it checks, each case a PASS or FAIL line:
//   prompt_key.json  /select, /switch, /login answer "Use /account <email>." and are never sent, on all three send
//                    keys and in every state; /model and /effort go to the server as text and are never queued;
//                    /help opens help; an empty Command-Enter with prompts queued wakes the AI (nudge + take_queue).
//   help.json        the help rows for /model, /effort, /account, /help; no row for the removed commands; and no
//                    chord opens help (checked against workspace.star dispatch_key, which exists today).
//   history.json     Up/Down history of a session includes submitted commands, at their place, newest first; no
//                    wrap; Down past the newest is the empty prompt.
//
// The binding to v2 (one place, below): the module scripts/views/commands.star with
//   prompt_key(state, config)            -> list of ops, v1 window.star handle("prompt_key", ...)'s shape
//   command_help_rows(config)            -> list of {"id", "keys", "text"}, v1 _command_rows's shape
//   prompt_history(tab, commands)        -> list of strings, newest first (v1 PromptCommands::entries)
//   prompt_history_step(index, key, history) -> new index, -1 the empty prompt (v1 PromptHistory::key)
// Names follow v1's (port, don't redesign). If the port lands under other names, change only kCommands* below.
//
// Expected on v2 at 2542e007f: scripts/views/commands.star does not exist, so every prompt_key, help-row and history
// case FAILs as "missing"; the no-help-chord cases PASS (workspace.star binds no help key).
//
// Pure: no clock, no sockets, no network. Exit 0 only when every case passes.

#include "../../../../scripts/views/host/views_host.h"
#include "../../../../scripts/views/host/json_lite.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <sstream>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace {

using nexus::views::CallOutcome;
using nexus::views::CompileReport;
using nexus::views::ViewsHost;
namespace detail = nexus::views::detail;
using detail::JsonArray;
using detail::JsonObject;
using detail::JsonValue;
namespace fs = std::filesystem;

const char* const kCommandsModule = "scripts/views/commands.star";
const char* const kCommandsPromptKey = "prompt_key";
const char* const kCommandsHelpRows = "command_help_rows";
const char* const kCommandsHistory = "prompt_history";
const char* const kCommandsHistoryStep = "prompt_history_step";
const char* const kWorkspaceModule = "scripts/views/workspace.star";

int g_pass = 0;
int g_fail = 0;

void report(const std::string& id, bool ok, const std::string& why = {}) {
    if (ok) {
        ++g_pass;
        std::printf("PASS row-35 %s\n", id.c_str());
    } else {
        ++g_fail;
        std::printf("FAIL row-35 %s: %s\n", id.c_str(), why.c_str());
    }
}

bool read_json(const fs::path& path, JsonValue& out, std::string& err) {
    std::ifstream in(path, std::ios::in | std::ios::binary);
    if (!in.is_open()) {
        err = "cannot open " + path.string();
        return false;
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    return detail::parse_json(ss.str(), out, err);
}

const JsonValue* field(const JsonValue& obj, const std::string& key) {
    const JsonObject* o = obj.as_object();
    if (!o) return nullptr;
    const auto it = o->find(key);
    return it == o->end() ? nullptr : &it->second;
}

std::string str(const JsonValue* v) { return v ? v->as_string_or("") : std::string(); }

const JsonArray& arr(const JsonValue* v) {
    static const JsonArray empty;
    const JsonArray* a = v ? v->as_array() : nullptr;
    return a ? *a : empty;
}

// A JSON array of call arguments.
std::string args(std::initializer_list<JsonValue> values) {
    return detail::json_dump(JsonValue(JsonArray(values)));
}

bool call_json(const ViewsHost& host, const char* module, const char* fn, const std::string& a, JsonValue& out,
               std::string& why) {
    const CallOutcome r = host.call(module, fn, a);
    if (!r.ok) {
        why = std::string(module) + " " + fn + ": " + r.error;
        return false;
    }
    std::string err;
    if (!detail::parse_json(r.result_json, out, err)) {
        why = "unparseable result " + r.result_json + ": " + err;
        return false;
    }
    return true;
}

// Help: no chord opens it (v1 #1046). Runs against workspace.star's dispatcher, which v2 has today.
void no_help_chords(const ViewsHost& base, const JsonValue& help) {
    for (const auto& chord : arr(field(help, "no_help_chords"))) {
        const std::string id = "no-help-chord " + chord.as_string_or("");
        JsonValue out;
        std::string why;
        if (!call_json(base, kWorkspaceModule, "dispatch_key",
                       args({chord, JsonValue("ai"), JsonValue(true), JsonValue(false), JsonValue(JsonObject{}),
                             JsonValue(JsonArray{}), JsonValue(false)}),
                       out, why)) {
            report(id, false, why);
            continue;
        }
        const std::string intent = str(field(out, "intent")), command = str(field(out, "command"));
        const bool opens_help = intent.find("help") != std::string::npos || command.find("help") != std::string::npos;
        report(id, !opens_help, "bound to " + command + " / " + intent);
    }
}

void prompt_key_cases(const ViewsHost* cmd, const std::string& missing, const JsonValue& fx) {
    const JsonValue config = field(fx, "config") ? *field(fx, "config") : JsonValue(JsonObject{});
    const JsonObject* defaults = field(fx, "state_defaults") ? field(fx, "state_defaults")->as_object() : nullptr;
    for (const auto& c : arr(field(fx, "cases"))) {
        const std::string id = "prompt_key " + str(field(c, "id"));
        if (!cmd) {
            report(id, false, missing);
            continue;
        }
        JsonObject state = defaults ? *defaults : JsonObject{};
        if (const JsonValue* s = field(c, "state"); s && s->as_object())
            for (const auto& [k, v] : *s->as_object()) state[k] = v;
        JsonValue out;
        std::string why;
        if (!call_json(*cmd, kCommandsModule, kCommandsPromptKey, args({JsonValue(state), config}), out, why)) {
            report(id, false, why);
            continue;
        }
        const JsonValue* expect = field(c, "expect");
        report(id, expect && out == *expect,
               "got " + detail::json_dump(out) + ", v1 " + (expect ? detail::json_dump(*expect) : "?"));
    }
}

void help_row_cases(const ViewsHost* cmd, const std::string& missing, const JsonValue& help) {
    JsonValue rows;
    std::string why = missing;
    const bool have = cmd && call_json(*cmd, kCommandsModule, kCommandsHelpRows,
                                       args({JsonValue(JsonObject{})}), rows, why);
    for (const auto& want : arr(field(help, "rows"))) {
        const std::string id = "help-row " + str(field(want, "form"));
        if (!have) {
            report(id, false, why);
            continue;
        }
        bool found = false;
        for (const auto& row : arr(&rows)) {
            if (str(field(row, "id")) != str(field(want, "id"))) continue;
            bool form = false;
            for (const auto& k : arr(field(row, "keys"))) form = form || k.as_string_or("") == str(field(want, "form"));
            found = found || (form && str(field(row, "text")) == str(field(want, "text")));
        }
        report(id, found, "no row {" + str(field(want, "form")) + ": " + str(field(want, "text")) + "} in " +
                               detail::json_dump(rows));
    }
    for (const auto& gone : arr(field(help, "absent_ids"))) {
        const std::string id = "help-row-absent " + gone.as_string_or("");
        if (!have) {
            report(id, false, why);
            continue;
        }
        bool listed = false;
        for (const auto& row : arr(&rows)) listed = listed || str(field(row, "id")) == gone.as_string_or("");
        report(id, !listed, "a removed command is listed");
    }
}

void history_cases(const ViewsHost* cmd, const std::string& missing, const JsonValue& fx) {
    for (const auto& c : arr(field(fx, "lists"))) {
        const std::string id = "history " + str(field(c, "id"));
        if (!cmd) {
            report(id, false, missing);
            continue;
        }
        JsonValue out;
        std::string why;
        if (!call_json(*cmd, kCommandsModule, kCommandsHistory, args({*field(c, "tab"), *field(c, "commands")}), out,
                       why)) {
            report(id, false, why);
            continue;
        }
        const JsonValue* expect = field(c, "expect");
        report(id, expect && out == *expect,
               "got " + detail::json_dump(out) + ", v1 " + (expect ? detail::json_dump(*expect) : "?"));
    }
    const JsonValue* steps = field(fx, "steps");
    if (!steps) return;
    const JsonValue history = *field(*steps, "history");
    const JsonArray& list = arr(&history);
    std::int64_t index = -1;
    int n = 0;
    for (const auto& s : arr(field(*steps, "sequence"))) {
        const std::string id = "history-step " + std::to_string(++n) + " " + str(field(s, "key"));
        if (!cmd) {
            report(id, false, missing);
            continue;
        }
        JsonValue out;
        std::string why;
        if (!call_json(*cmd, kCommandsModule, kCommandsHistoryStep,
                       args({JsonValue(index), *field(s, "key"), history}), out, why) ||
            !out.is_int()) {
            report(id, false, why.empty() ? "not an index: " + detail::json_dump(out) : why);
            continue;
        }
        index = std::get<std::int64_t>(out.data);
        const std::string draft =
            index >= 0 && static_cast<std::size_t>(index) < list.size() ? list[index].as_string_or("") : "";
        const JsonValue* want_index = field(s, "index");
        const bool ok = want_index && want_index->is_int() && std::get<std::int64_t>(want_index->data) == index &&
                        draft == str(field(s, "draft"));
        report(id, ok, "index " + std::to_string(index) + " draft \"" + draft + "\", v1 index " +
                           (want_index ? detail::json_dump(*want_index) : "?") + " draft \"" + str(field(s, "draft")) +
                           "\"");
    }
}

}  // namespace

#include "../common/parity_line.h"
int main(int argc, char** argv) {
    std::string root, fixtures;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string a = argv[i];
        if (a == "--root") root = argv[i + 1];
        if (a == "--fixtures") fixtures = argv[i + 1];
    }
    if (root.empty()) {
        std::fprintf(stderr, "usage: %s --root <repo> [--fixtures <dir>]\n", argv[0]);
        return 2;
    }
    if (fixtures.empty()) fixtures = (fs::path(root) / "tests/fixtures/v1-parity/row-35").string();

    JsonValue prompt_key, help, history;
    std::string err;
    for (auto [name, into] : {std::pair<const char*, JsonValue*>{"prompt_key.json", &prompt_key},
                              {"help.json", &help}, {"history.json", &history}}) {
        if (!read_json(fs::path(fixtures) / name, *into, err)) {
            std::fprintf(stderr, "row-35: fixture %s: %s\n", name, err.c_str());
            return 2;
        }
    }

    ViewsHost base;
    const CompileReport base_rep = base.load_from_directory(root, true);
    if (!base_rep.ok) {
        std::fprintf(stderr, "row-35: v2 scripts/views does not load: %s\n", base_rep.error.c_str());
        return 2;
    }
    no_help_chords(base, help);

    // The command table's module: missing on v2 today.
    ViewsHost commands;
    const ViewsHost* cmd = nullptr;
    std::string missing;
    if (!fs::exists(fs::path(root) / kCommandsModule)) {
        missing = std::string("missing on v2: ") + kCommandsModule + " (no slash-command table in scripts/views)";
    } else {
        const CompileReport rep = commands.load_from_directory(root, true, {kCommandsModule});
        if (rep.ok) cmd = &commands;
        else missing = std::string(kCommandsModule) + " does not load: " + rep.error;
    }
    prompt_key_cases(cmd, missing, prompt_key);
    help_row_cases(cmd, missing, help);
    history_cases(cmd, missing, history);

    std::printf("row-35 views: %d passed, %d failed\n", g_pass, g_fail);
    parity_line("v1_parity_row35_views", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
