// v1-parity acceptance test of /merge (card merge): v1's behaviour, kept as data in
// tests/fixtures/v1-parity/merge/cases.json (from main 01058c7a, each case citing its lines), checked against v2.
// The nexus_bus_status action list in that fixture is v1.0.80: restart is in the list. A deliberate v2
// difference belongs in overrides.json beside the case file, applied by the shared loader.
//
// The AI's side goes through v2's MCP surface (McpServer::handle_json): tools/list, and nexus_bus_status with action
// name and show sessions, exactly as an AI's harness sends them. The person's side (/merge, /close all), the words and
// the state machine go through merge_parity_adapter.h, which the port implements. With no adapter (v2 today), the mcp
// cases still run against v2's own broker, and every other case fails as "no v2 surface".
//
// No clock, socket, network or process: the fallback broker's process runner is a recording stub that runs nothing.
// Usage: v1_parity_merge_test [cases.json]   Exit 0 only when every case passes.

#include "tests/behaviour/v1-parity/merge/merge_parity_adapter.h"
#include "tests/behaviour/v1-parity/common/overrides.h"

#include <filesystem>
#include "../common/v1_check.h"

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#ifndef NEXUS_MERGE_FIXTURE
#define NEXUS_MERGE_FIXTURE "tests/fixtures/v1-parity/merge/cases.json"
#endif

namespace {

using nexus::app::broker::BrokerConfig;
using nexus::app::broker::CallerContext;
using nexus::app::broker::CommandOutput;
using nexus::app::broker::CommandSpec;
using nexus::app::broker::JsonValue;
using nexus::app::broker::McpServer;
using nexus::app::broker::ProcessRunner;
using nexus::app::broker::dump_json;
using nexus::app::broker::parse_json;
namespace parity = nexus::v1parity::merge;

std::string str(const JsonValue& v, const char* key) {
    std::string out;
    v.get_string(key, out);
    return out;
}
bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
bool startsWith(const std::string& text, const std::string& head) { return text.compare(0, head.size(), head) == 0; }
std::string in_quotes(const std::string& s) { return dump_json(JsonValue::make_string(s)); }

// ---- aliases: "one", "made", ... stand for the ids the world gives ----

using Aliases = std::map<std::string, std::int64_t>;

std::string fill(std::string text, const Aliases& aliases) {
    for (const auto& [name, id] : aliases) {
        const std::string mark = "{" + name + "}", value = std::to_string(id);
        for (std::size_t at = text.find(mark); at != std::string::npos; at = text.find(mark, at + value.size()))
            text.replace(at, mark.size(), value);
    }
    return text;
}

// Every "{alias}" in a string replaced by its id; the value of a "session" key, and each of an "ids" list, is an alias
// alone and becomes the id as a number.
bool resolve(JsonValue& v, const Aliases& aliases, std::string& why, const std::string& key = "") {
    if (v.is_string()) {
        if (key == "session" || key == "ids") {
            const auto it = aliases.find(v.string_val);
            if (it == aliases.end()) {
                why = "no session bound as \"" + v.string_val + "\"";
                return false;
            }
            v = JsonValue::make_int(it->second);
            return true;
        }
        v.string_val = fill(v.string_val, aliases);
        return true;
    }
    if (v.is_array()) {
        for (auto& e : v.array_val)
            if (!resolve(e, aliases, why, key == "ids" ? key : "")) return false;
        return true;
    }
    if (v.is_object())
        for (auto& [k, e] : v.object_val)
            if (k != "as" && !resolve(e, aliases, why, k)) return false;
    return true;
}

// ---- matching what v2 says against what v1 said ----

bool same(const JsonValue& a, const JsonValue& b) { return dump_json(a) == dump_json(b); }

// A text against an expectation's text keys: text (exact), starts_with, contains, lacks, in_order.
bool matchText(const JsonValue& expect, const std::string& text, std::string& why) {
    std::string want;
    if (expect.get_string("text", want) && text != want) {
        why = "text: expected " + in_quotes(want) + ", got " + in_quotes(text);
        return false;
    }
    if (expect.get_string("starts_with", want) && !startsWith(text, want)) {
        why = "expected to start with " + in_quotes(want) + ", got " + in_quotes(text);
        return false;
    }
    if (const JsonValue* list = expect.find("contains"))
        for (const auto& p : list->array_val)
            if (!has(text, p.string_val)) {
                why = "expected to contain " + in_quotes(p.string_val) + ", got " + in_quotes(text);
                return false;
            }
    if (const JsonValue* list = expect.find("lacks"))
        for (const auto& p : list->array_val)
            if (has(text, p.string_val)) {
                why = "expected not to contain " + in_quotes(p.string_val) + ", got " + in_quotes(text);
                return false;
            }
    if (const JsonValue* list = expect.find("in_order")) {
        std::size_t from = 0;
        for (const auto& p : list->array_val) {
            const std::size_t at = text.find(p.string_val, from);
            if (at == std::string::npos) {
                why = "expected " + in_quotes(p.string_val) + " after the parts before it, got " + in_quotes(text);
                return false;
            }
            from = at + p.string_val.size();
        }
    }
    return true;
}

bool isTextKey(const std::string& k) {
    return k == "text" || k == "starts_with" || k == "contains" || k == "lacks" || k == "in_order";
}

// One transcript entry ({kind, text, compaction}) against {kind, compaction, and text keys}.
bool matchEntry(const JsonValue& expect, const JsonValue* entry, const char* which, std::string& why) {
    if (entry == nullptr) {
        why = std::string(which) + ": no entry";
        return false;
    }
    for (const auto& [k, v] : expect.object_val) {
        if (isTextKey(k)) continue;
        const JsonValue* g = entry->find(k);
        if (g == nullptr || !same(v, *g)) {
            why = std::string(which) + "." + k + ": expected " + dump_json(v) + ", got " + (g ? dump_json(*g) : "(none)");
            return false;
        }
    }
    std::string w;
    if (!matchText(expect, str(*entry, "text"), w)) {
        why = std::string(which) + " " + w;
        return false;
    }
    return true;
}

// An observed object against an expectation. Plain keys are equal; text keys check observed "text"; a session view's
// derived keys (first, last, entries_count, no_kind, lacks_text) read its "entries".
bool matchObserved(const JsonValue& expect, const JsonValue& got, std::string& why) {
    const JsonValue* entries = got.find("entries");
    const auto& list = entries && entries->is_array() ? entries->array_val : std::vector<JsonValue>{};
    for (const auto& [k, v] : expect.object_val) {
        if (isTextKey(k)) continue;
        if (k == "first" || k == "last") {
            if (!matchEntry(v, list.empty() ? nullptr : (k == "first" ? &list.front() : &list.back()), k.c_str(), why))
                return false;
        } else if (k == "entries_count") {
            if (static_cast<std::int64_t>(list.size()) != v.int_val) {
                why = "entries_count: expected " + std::to_string(v.int_val) + ", got " + std::to_string(list.size());
                return false;
            }
        } else if (k == "no_kind") {
            for (const auto& e : list)
                if (str(e, "kind") == v.string_val) {
                    why = "an entry of kind " + v.string_val + ": " + in_quotes(str(e, "text"));
                    return false;
                }
        } else if (k == "lacks_text") {
            for (const auto& e : list)
                for (const auto& p : v.array_val)
                    if (has(str(e, "text"), p.string_val)) {
                        why = "an entry says " + in_quotes(p.string_val) + ": " + in_quotes(str(e, "text"));
                        return false;
                    }
        } else {
            const JsonValue* g = got.find(k);
            if (g == nullptr || !same(v, *g)) {
                why = k + ": expected " + dump_json(v) + ", got " + (g ? dump_json(*g) : "(none)");
                return false;
            }
        }
    }
    return matchText(expect, str(got, "text"), why);
}

// ---- v2's MCP surface ----

class NothingRuns final : public ProcessRunner {
public:
    std::vector<CommandSpec> specs;
    CommandOutput run(const CommandSpec& spec, int, std::string_view) override {
        specs.push_back(spec);
        CommandOutput out;
        out.exit_code = 0;
        return out;
    }
};

struct Reply {
    bool isError = true;
    std::string text;
    JsonValue doc;
};

Reply call(McpServer& srv, const CallerContext& caller, std::int64_t id, const std::string& method,
           const JsonValue* params) {
    JsonValue req = JsonValue::make_object();
    req.set("jsonrpc", JsonValue::make_string("2.0"));
    req.set("id", JsonValue::make_int(id));
    req.set("method", JsonValue::make_string(method));
    if (params) req.set("params", *params);
    Reply r;
    std::string why;
    if (!parse_json(srv.handle_json(caller, dump_json(req)), r.doc, why, false, 16u << 20)) {
        r.text = "unreadable reply: " + why;
        return r;
    }
    if (const JsonValue* err = r.doc.find("error")) {
        r.text = str(*err, "message");
        return r;
    }
    if (const JsonValue* res = r.doc.find("result")) {
        r.isError = false;
        res->get_bool("isError", r.isError);
        if (const JsonValue* content = res->find("content"); content && content->is_array() && !content->array_val.empty())
            content->array_val[0].get_string("text", r.text);
    }
    return r;
}

Reply callTool(McpServer& srv, const CallerContext& caller, std::int64_t id, const std::string& tool,
               const JsonValue& arguments) {
    JsonValue params = JsonValue::make_object();
    params.set("name", JsonValue::make_string(tool));
    params.set("arguments", arguments);
    return call(srv, caller, id, "tools/call", &params);
}

bool matchReply(const JsonValue& expect, const Reply& r, std::string& why) {
    bool wantError = false;
    if (expect.get_bool("is_error", wantError) && wantError != r.isError) {
        why = std::string("is_error: expected ") + (wantError ? "true" : "false") + ", got " + (r.isError ? "true" : "false") +
              " (" + in_quotes(r.text) + ")";
        return false;
    }
    return matchText(expect, r.text, why);
}

// v2's broker as it is, for the mcp cases when no adapter gives a world: its own registry and dispatch, an AI "ada"
// bound by the server, a process runner that runs nothing.
struct Fallback {
    NothingRuns runner;
    std::unique_ptr<McpServer> srv;
    CallerContext caller;
    Fallback() {
        BrokerConfig cfg;
        cfg.process_runner = &runner;
        cfg.enforce_peer_uid = false;
        srv = std::make_unique<McpServer>(std::move(cfg));
        caller.ai_name = "ada";
        caller.owner = "glenn";
        caller.workspace_org = "mas-bandwidth";
        caller.session_id = "v1-parity-merge";
    }
};

// ---- the cases ----

struct Run {
    std::unique_ptr<parity::Adapter> adapter;
    std::int64_t rpc = 0;
};

bool runPure(Run& r, const JsonValue& c, std::string& why) {
    if (!r.adapter) {
        why = "no v2 surface: v2 has no /merge (no merge_parity_adapter)";
        return false;
    }
    JsonValue out;
    if (!r.adapter->pure(str(c, "kind"), *c.find("input"), out, why)) return false;
    return matchObserved(*c.find("expect"), out, why);
}

bool runMachine(Run& r, const JsonValue& c, std::string& why) {
    if (!r.adapter) {
        why = "no v2 surface: v2 has no /merge state machine (no merge_parity_adapter)";
        return false;
    }
    const JsonValue& steps = *c.find("steps");
    std::vector<JsonValue> observed;
    if (!r.adapter->run(*c.find("input"), steps, observed, why)) return false;
    for (std::size_t i = 0; i < steps.array_val.size(); ++i) {
        if (i >= observed.size()) {
            why = "step " + std::to_string(i + 1) + ": nothing observed";
            return false;
        }
        std::string w;
        if (!matchObserved(*steps.array_val[i].find("expect"), observed[i], w)) {
            why = "step " + std::to_string(i + 1) + " (" + str(steps.array_val[i], "op") + "): " + w;
            return false;
        }
    }
    return true;
}

bool runHub(Run& r, const JsonValue& c, std::string& why) {
    if (!r.adapter) {
        why = "no v2 surface: v2 has no /merge or /close all for the person to type (no merge_parity_adapter)";
        return false;
    }
    std::unique_ptr<parity::World> world = r.adapter->world();
    if (!world) {
        why = "the adapter made no world";
        return false;
    }
    Aliases aliases;
    std::map<std::string, std::int64_t> counts;
    std::size_t n = 0;
    for (JsonValue step : c.find("steps")->array_val) {
        ++n;
        const std::string op = str(step, "op"), as = str(step, "as");
        const auto fail = [&](const std::string& w) {
            why = "step " + std::to_string(n) + " (" + op + "): " + w;
            return false;
        };
        std::string w;
        if (!resolve(step, aliases, w)) return fail(w);
        const JsonValue* expect = step.find("expect");
        if (op == "mcp") {
            CallerContext caller;
            std::int64_t session = 0;
            step.get_int("session", session);
            McpServer* srv = world->mcp(static_cast<std::uint64_t>(session), caller);
            if (srv == nullptr) return fail("no MCP server for the session's AI");
            const Reply reply = callTool(*srv, caller, ++r.rpc, str(step, "tool"), *step.find("arguments"));
            if (expect && !matchReply(*expect, reply, w)) return fail(w);
            continue;
        }
        JsonValue observed;
        if (!world->step(step, observed, w)) return fail(w.empty() ? "v2 could not carry it out" : w);
        std::int64_t id = 0;
        if (!as.empty() && observed.get_int("id", id)) aliases[as] = id;
        std::int64_t count = 0;
        if (!as.empty() && observed.get_int("count", count)) counts[as] = count;
        if (expect == nullptr) continue;
        std::string sameAs;
        if (expect->get_string("same_as", sameAs)) {
            observed.get_int("count", count);
            if (!counts.count(sameAs) || counts[sameAs] != count)
                return fail("count: expected " + std::to_string(counts[sameAs]) + ", got " + std::to_string(count));
            continue;
        }
        if (!matchObserved(*expect, observed, w)) return fail(w);
    }
    return true;
}

bool runMcp(Run& r, Fallback& fb, const JsonValue& c, std::string& why) {
    std::unique_ptr<parity::World> world = r.adapter ? r.adapter->world() : nullptr;
    McpServer* srv = fb.srv.get();
    CallerContext caller = fb.caller;
    std::int64_t session = 0;
    if (world) {
        JsonValue open = JsonValue::make_object(), got;
        open.set("op", JsonValue::make_string("open"));
        open.set("ai", JsonValue::make_string("ada"));
        if (!world->step(open, got, why) || !got.get_int("id", session)) {
            why = "open a session of ada: " + why;
            return false;
        }
        srv = world->mcp(static_cast<std::uint64_t>(session), caller);
        if (srv == nullptr) {
            why = "no MCP server for ada's session";
            return false;
        }
    }
    const JsonValue& request = *c.find("request");
    const JsonValue& expect = *c.find("expect");
    if (str(request, "method") == "tools/list") {
        const Reply reply = call(*srv, caller, ++r.rpc, "tools/list", nullptr);
        const JsonValue* res = reply.doc.find("result");
        const JsonValue* tools = res ? res->find("tools") : nullptr;
        const JsonValue* tool = nullptr;
        if (tools && tools->is_array())
            for (const auto& t : tools->array_val)
                if (str(t, "name") == str(expect, "tool")) tool = &t;
        if (tool == nullptr) {
            why = "tools/list has no " + str(expect, "tool");
            return false;
        }
        const JsonValue* schema = tool->find("inputSchema");
        const JsonValue* props = schema ? schema->find("properties") : nullptr;
        const JsonValue* action = props ? props->find("action") : nullptr;
        const JsonValue* actions = action ? action->find("enum") : nullptr;
        for (const auto& want : expect.find("action_enum_has")->array_val) {
            bool found = false;
            if (actions && actions->is_array())
                for (const auto& a : actions->array_val) found = found || a.string_val == want.string_val;
            if (!found) {
                why = "inputSchema action enum lacks " + in_quotes(want.string_val) + ": " +
                      (actions ? dump_json(*actions) : std::string("(no enum)"));
                return false;
            }
        }
        for (const auto& want : expect.find("properties_have")->array_val)
            if (!props || !props->find(want.string_val)) {
                why = "inputSchema has no property " + in_quotes(want.string_val);
                return false;
            }
        const std::string desc = str(*tool, "description");
        for (const auto& want : expect.find("description_contains")->array_val)
            if (!has(desc, want.string_val)) {
                why = "description lacks " + in_quotes(want.string_val) + ": " + in_quotes(desc);
                return false;
            }
        return true;
    }
    const Reply reply = callTool(*srv, caller, ++r.rpc, str(request, "name"), *request.find("arguments"));
    if (!matchReply(expect, reply, why)) return false;
    std::string kept;
    if (expect.get_string("session_name", kept)) {
        if (!world) {
            why = "no v2 surface to read the session's name (no merge_parity_adapter)";
            return false;
        }
        JsonValue observe = JsonValue::make_object(), got;
        observe.set("op", JsonValue::make_string("observe"));
        observe.set("session", JsonValue::make_int(session));
        if (!world->step(observe, got, why)) return false;
        if (str(got, "name") != kept) {
            why = "session name: expected " + in_quotes(kept) + ", got " + in_quotes(str(got, "name"));
            return false;
        }
    }
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_merge");
    // v2 has no /merge (row 4.15). Every failing case is pinned below.
    v1p::expected_fail({
        {"format/label", "v2 has no /merge"},
        {"format/labelled-own", "v2 has no /merge"},
        {"format/labelled-other-ai", "v2 has no /merge"},
        {"format/labelled-not-digits", "v2 has no /merge"},
        {"format/labelled-leading-zero", "v2 has no /merge"},
        {"format/labelled-no-id", "v2 has no /merge"},
        {"format/bubble-merge", "v2 has no /merge"},
        {"format/bubble-close-all", "v2 has no /merge"},
        {"format/bubble-labels-merge", "v2 has no /merge"},
        {"format/bubble-labels-close-all", "v2 has no /merge"},
        {"format/bubble-labels-not-a-bubble", "v2 has no /merge"},
        {"format/bubble-labels-compaction", "v2 has no /merge"},
        {"format/opening", "v2 has no /merge"},
        {"format/lowered", "v2 has no /merge"},
        {"format/lowered-ascii-only", "v2 has no /merge"},
        {"format/render-person", "v2 has no /merge"},
        {"format/render-ai", "v2 has no /merge"},
        {"format/render-queued", "v2 has no /merge"},
        {"format/render-no-time", "v2 has no /merge"},
        {"format/render-indented", "v2 has no /merge"},
        {"format/render-tool", "v2 has no /merge"},
        {"format/render-message", "v2 has no /merge"},
        {"format/render-unforgeable", "v2 has no /merge"},
        {"format/interleave", "v2 has no /merge"},
        {"format/interleave-clock-set-back", "v2 has no /merge"},
        {"format/interleave-open-and-empty-left-out", "v2 has no /merge"},
        {"format/within-day-line", "v2 has no /merge"},
        {"format/summary-prompt", "v2 has no /merge"},
        {"format/summary-prompt-left-out", "v2 has no /merge"},
        {"choice/highest-each-on-its-own", "v2 has no /merge"},
        {"choice/all-default-stays-default", "v2 has no /merge"},
        {"choice/fable-above-opus", "v2 has no /merge"},
        {"choice/newer-version-wins", "v2 has no /merge"},
        {"choice/1m-variant-above-plain", "v2 has no /merge"},
        {"choice/alias-ranked-by-catalog", "v2 has no /merge"},
        {"choice/unknowable-default-never-downgraded", "v2 has no /merge"},
        {"choice/named-provably-above-default", "v2 has no /merge"},
        {"choice/catalog-default-resolved", "v2 has no /merge"},
        {"choice/max-effort-above-any-default", "v2 has no /merge"},
        {"choice/no-ranking-refused", "v2 has no /merge"},
        {"choice/unranked-model-refused", "v2 has no /merge"},
        {"choice/unranked-effort-refused", "v2 has no /merge"},
        {"choice/codex-version", "v2 has no /merge"},
        {"choice/codex-mini-below-full", "v2 has no /merge"},
        {"choice/codex-no-catch-all", "v2 has no /merge"},
        {"choice/level-models-refused", "v2 has no /merge"},
        {"choice/effort-falls-to-what-model-takes", "v2 has no /merge"},
        {"run/run-busy-stopped-then-one-pass", "v2 has no /merge"},
        {"run/run-done-stays-done", "v2 has no /merge"},
        {"run/run-restart-mid-pass", "v2 has no /merge"},
        {"run/run-close-all-no-pass", "v2 has no /merge"},
        {"run/run-loaded-back-stays-out", "v2 has no /merge"},
        {"run/run-gone-counts-as-archived", "v2 has no /merge"},
        {"run/run-clear-ends-as-close-all", "v2 has no /merge"},
        {"hub/merge-named-merged-highest-busy-stopped", "v2 has no /merge"},
        {"hub/merge-stops-busy-at-once", "v2 has no /merge"},
        {"hub/close-all-stops-busy-at-once", "v2 has no /merge"},
        {"hub/close-all-tab-setting-and-new-name", "v2 has no /merge"},
        {"hub/merge-only-this-ais-sessions", "v2 has no /merge"},
        {"hub/merge-failed-pass-gives-back", "v2 has no /merge"},
        {"hub/merge-empty-summary-fails", "v2 has no /merge"},
        {"hub/merge-refused-unranked-harness", "v2 has no /merge"},
        {"hub/merge-refused-primary", "v2 has no /merge"},
        {"mcp/tools-list-name-action", "v2 has no /merge"},
        {"mcp/name-lowercased", "v2 has no /merge"},
        {"mcp/name-first-line-trimmed", "v2 has no /merge"},
        {"mcp/name-cut-at-48-chars", "v2 has no /merge"},
        {"mcp/name-1024-chars-taken", "v2 has no /merge"},
    });
    {
    const std::string path = argc > 1 ? argv[1] : NEXUS_MERGE_FIXTURE;
    std::ifstream f(path, std::ios::binary);
    std::stringstream ss;
    ss << f.rdbuf();
    JsonValue doc;
    std::string why;
    SETUP(f && parse_json(ss.str(), doc, why, false, 16u << 20) && doc.find("cases"),
          "cannot read the fixture " + path + ": " + why);
    JsonValue* cases = doc.mutable_find("cases");
    SETUP(cases != nullptr && cases->is_array(), "cannot read the fixture " + path + ": cases is not an array");
    std::string ov_err;
    int differ_n = 0;
    const std::filesystem::path ov = std::filesystem::path(path).parent_path() / "overrides.json";
    SETUP(nexus::v1_parity::apply_case_overrides(*cases, ov, "v1_parity_merge", ov_err, differ_n), ov_err);
    Run r;
#if defined(NEXUS_V2_MERGE_PARITY_ADAPTER)
    r.adapter = make_merge_parity_adapter();
#endif
    Fallback fb;
    std::map<std::string, std::pair<int, int>> byKind;
    for (const auto& c : doc.find("cases")->array_val) {
        const std::string kind = str(c, "kind"), id = str(c, "id");
        std::string w;
        bool ok = false;
        if (kind == "format" || kind == "choice") ok = runPure(r, c, w);
        else if (kind == "run") ok = runMachine(r, c, w);
        else if (kind == "hub") ok = runHub(r, c, w);
        else if (kind == "mcp") ok = runMcp(r, fb, c, w);
        else SETUP(false, "unknown case kind " + kind);
        (ok ? byKind[kind].first : byKind[kind].second)++;
        v1p::Case cc(kind + "/" + id);
        if (CHECK_V1(ok, w)) std::printf("PASS %s/%s\n", kind.c_str(), id.c_str());
    }
    for (const auto& [kind, pf] : byKind)
        std::printf("  %s: %d passed, %d failed\n", kind.c_str(), pf.first, pf.second);
    std::printf("v1-parity merge: %d named differences (%s)\n", differ_n,
                fb.runner.specs.empty() ? "no process asked for" : "the fallback broker asked for a process; none ran");
    }
    return v1p::finish();
}
