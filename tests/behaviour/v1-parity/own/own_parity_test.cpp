// v1 parity, card `own`: nexus_own (declare, release by own-<n> or ended-work-<n>, list) and the ended-work notice,
// driven through v2's MCP surface (app/broker McpServer::handle_json) and v2's ended-work tracker (app/jobs
// EndedWorkTracker::write_notice), compared with v1's behaviour as data: tests/fixtures/v1-parity/own/cases.json
// (its README cites the main source lines of each case).
//
// Expected to FAIL on v2 as of e7a726da4: v2's nexus_own answers in its own words, keeps no wall clock, loses the
// ledger on a new server, and cannot release an ended-work notice. Each case prints PASS or FAIL with what differed;
// the exit status is the number of failed cases (capped at 125), 0 when v2 behaves as v1 did.
//
// Two adapter points name what a v2 port must expose, and are the only lines a port should need to touch here:
//   Harness::restart          a new McpServer over the same durable state (today: a fresh McpServer, which forgets)
//   Harness::plant_ended_work a notice of ended work waiting for a conversation (today: no way through the MCP
//                             surface, so it returns false and the case fails, saying so)
// No real time, sockets, network or processes: the clock is the fixture's, and nothing is run.

#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/engine/jobs_store.h"
#include "jobs/jobs.h"

#include <map>

#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#ifndef NEXUS_OWN_FIXTURE
#error "NEXUS_OWN_FIXTURE must name tests/fixtures/v1-parity/own/cases.json"
#endif

namespace {

using nexus::app::broker::BrokerConfig;
using nexus::app::broker::CallerContext;
using nexus::app::broker::JsonKind;
using nexus::app::broker::JsonValue;
using nexus::app::broker::McpServer;
using nexus::app::broker::dump_json;
using nexus::app::broker::parse_json;

int g_failed = 0;
int g_passed = 0;

void report(const std::string& name, const std::string& problem) {
    if (problem.empty()) {
        ++g_passed;
        std::printf("PASS %s\n", name.c_str());
    } else {
        ++g_failed;
        std::printf("FAIL %s\n%s\n", name.c_str(), problem.c_str());
    }
}

// JSON equality with object keys in any order (a schema is compared as data, not as text).
bool json_equal(const JsonValue& a, const JsonValue& b) {
    if (a.is_number() && b.is_number()) return a.as_double() == b.as_double();
    if (a.kind != b.kind) return false;
    switch (a.kind) {
        case JsonKind::null_v: return true;
        case JsonKind::bool_v: return a.bool_val == b.bool_val;
        case JsonKind::string_v: return a.string_val == b.string_val;
        case JsonKind::array_v:
            if (a.array_val.size() != b.array_val.size()) return false;
            for (std::size_t i = 0; i < a.array_val.size(); ++i)
                if (!json_equal(a.array_val[i], b.array_val[i])) return false;
            return true;
        case JsonKind::object_v:
            if (a.object_val.size() != b.object_val.size()) return false;
            for (const auto& [key, value] : a.object_val) {
                const JsonValue* other = b.find(key);
                if (other == nullptr || !json_equal(value, *other)) return false;
            }
            return true;
        default: return false;
    }
}

std::string quoted(const std::string& text) {
    return dump_json(JsonValue::make_string(text));
}

struct Answer {
    bool is_error = true;
    std::string text;
};

// The v2 server under test, with the fixture's wall clock: the broker bound to the engine's A6 ledger and ended-work
// tracker (app/engine/jobs_store.h A6OwnedWorkHost), as the engine binds them, over stores that outlive a restart.
struct FixtureClock final : nexus::app::jobs::Clock {
    const std::uint64_t* ms = nullptr;
    std::int64_t now_seconds() override { return static_cast<std::int64_t>(*ms / 1000); }
};

struct Harness {
    std::uint64_t now_ms = 0;
    FixtureClock clock;
    nexus::app::jobs::MemoryAuditSink sink;
    std::unique_ptr<nexus::app::jobs::AuditLog> audit;
    nexus::app::jobs::MemoryOwnedStore owned_store;          // the durable state a restart keeps
    nexus::app::jobs::MemoryEndedWorkStore ended_store;
    std::unique_ptr<nexus::app::jobs::OwnedLedger> ledger;
    std::unique_ptr<nexus::app::jobs::EndedWorkTracker> ended;
    std::unique_ptr<nexus::app::engine::A6OwnedWorkHost> host;
    std::map<std::string, std::string> conversation_ai;    // each conversation's AI
    std::unique_ptr<McpServer> server;
    std::int64_t next_id = 1;

    Harness() {
        clock.ms = &now_ms;
        make(false);
    }

    void make(bool restarted) {
        namespace jobs = nexus::app::jobs;
        server.reset();
        host.reset();
        audit = std::make_unique<jobs::AuditLog>(clock, &sink);
        ledger = std::make_unique<jobs::OwnedLedger>(clock, *audit, &owned_store);
        ended = std::make_unique<jobs::EndedWorkTracker>(clock, *audit, &ended_store);
        if (!ledger->load().ok() || !ended->load().ok()) std::printf("harness: load failed\n");
        if (restarted && !ended->restore_after_restart().ok()) std::printf("harness: restore failed\n");
        host = std::make_unique<nexus::app::engine::A6OwnedWorkHost>(
            *ledger, ended.get(), [this](const std::string& sid, const std::string& ai) {
                const auto it = conversation_ai.find(sid);
                return it != conversation_ai.end() && it->second == ai;
            });
        BrokerConfig cfg;
        cfg.directory.owner = "person";
        cfg.clock_ms = [this] { return now_ms; };
        cfg.owned_work = host.get();
        server = std::make_unique<McpServer>(std::move(cfg));
    }

    // ADAPTER: a restart of the server over the same durable state: the same stores, loaded again, and the
    // ended-work tracker restored as the engine's start restores it.
    void restart() { make(true); }

    // ADAPTER: a notice of ended work as v1's driver end leaves it, in the durable state the server loads: lines as
    // sent (EndedWorkLine::text), v1's id, newer evidence seen while it was in flight (carried, so it waits as the
    // next notice's), and the next id. Loaded as the server loads its state (no restart: nothing was in flight then).
    bool plant_ended_work(const std::string& ai, const std::string& session, std::uint64_t notice,
                          const std::vector<std::string>& lines, const std::vector<std::string>& later,
                          std::uint64_t next_turn, std::string& why) {
        namespace jobs = nexus::app::jobs;
        std::vector<jobs::EndedSessionState> all;
        if (!ended_store.load_all(all).ok()) {
            why = "the ended-work store did not load";
            return false;
        }
        jobs::EndedSessionState st;
        st.session_id = session;
        st.live = false;
        st.active_notice_id = notice;
        st.carried_notice_id = later.empty() ? 0 : notice;
        st.next_notice_seq = next_turn != 0 ? next_turn : notice + 1;
        for (const auto& line : lines) {
            jobs::EndedWorkLine l;
            l.text = line;
            st.pending_lines.push_back(l);
        }
        for (const auto& line : later) {
            jobs::EndedWorkLine l;
            l.text = line;
            l.is_update = true;
            st.later_updates.push_back(l);
        }
        if (!ended_store.upsert(st).ok()) {
            why = "the ended-work store did not keep it";
            return false;
        }
        conversation_ai[session] = ai;
        make(false);
        return true;
    }

    static CallerContext caller(const std::string& ai, const std::string& session) {
        CallerContext c;
        c.ai_name = ai;
        c.owner = "person";
        c.workspace_org = "example-org";
        c.session_id = session;
        return c;
    }

    std::string rpc(const CallerContext& c, const std::string& method, const JsonValue* params) {
        JsonValue req = JsonValue::make_object();
        req.set("jsonrpc", JsonValue::make_string("2.0"));
        req.set("id", JsonValue::make_int(next_id++));
        req.set("method", JsonValue::make_string(method));
        if (params != nullptr) req.set("params", *params);
        return server->handle_json(c, dump_json(req));
    }

    Answer call(const std::string& ai, const std::string& session, const JsonValue& args) {
        JsonValue params = JsonValue::make_object();
        params.set("name", JsonValue::make_string("nexus_own"));
        params.set("arguments", args);
        const std::string reply = rpc(caller(ai, session), "tools/call", &params);
        Answer out;
        JsonValue doc;
        std::string why;
        if (!parse_json(reply, doc, why)) {
            out.text = "(unparseable reply: " + reply + ")";
            return out;
        }
        if (const JsonValue* err = doc.find("error")) {    // a JSON-RPC error is a refusal too
            err->get_string("message", out.text);
            return out;
        }
        const JsonValue* res = doc.find("result");
        if (res == nullptr) return out;
        res->get_bool("isError", out.is_error);
        const JsonValue* content = res->find("content");
        if (content != nullptr && content->is_array() && !content->array_val.empty())
            content->array_val[0].get_string("text", out.text);
        return out;
    }

    const JsonValue* tool(const std::string& name, JsonValue& holder) {
        const std::string reply = rpc(caller("wren", "7"), "tools/list", nullptr);
        std::string why;
        if (!parse_json(reply, holder, why)) return nullptr;
        const JsonValue* res = holder.find("result");
        const JsonValue* tools = res != nullptr ? res->find("tools") : nullptr;
        if (tools == nullptr || !tools->is_array()) return nullptr;
        for (const auto& t : tools->array_val) {
            std::string n;
            if (t.get_string("name", n) && n == name) return &t;
        }
        return nullptr;
    }
};

std::vector<std::string> strings(const JsonValue* array) {
    std::vector<std::string> out;
    if (array != nullptr && array->is_array())
        for (const auto& v : array->array_val) out.push_back(v.string_val);
    return out;
}

// One step's answer against its expectation; empty when it matches.
std::string compare(const JsonValue& expect, const Answer& got) {
    bool want_error = false;
    expect.get_bool("isError", want_error);
    std::string problem;
    if (got.is_error != want_error)
        problem += std::string("  isError: want ") + (want_error ? "true" : "false") + ", got " +
                   (got.is_error ? "true" : "false") + "\n";
    std::string text;
    if (expect.get_string("text", text) && got.text != text)
        problem += "  text: want " + quoted(text) + "\n        got  " + quoted(got.text) + "\n";
    if (const JsonValue* any = expect.find("text_any_of")) {
        bool hit = false;
        for (const auto& t : strings(any)) hit = hit || got.text == t;
        if (!hit) problem += "  text: want one of " + dump_json(*any) + "\n        got  " + quoted(got.text) + "\n";
    }
    for (const auto& part : strings(expect.find("contains")))
        if (got.text.find(part) == std::string::npos)
            problem += "  text: want it to contain " + quoted(part) + "\n        got  " + quoted(got.text) + "\n";
    return problem;
}

void run_scenario(const JsonValue& s) {
    std::string name;
    s.get_string("name", name);
    Harness h;
    std::string problem;
    const JsonValue* steps = s.find("steps");
    std::size_t index = 0;
    for (const auto& step : steps != nullptr ? steps->array_val : JsonValue::Array{}) {
        ++index;
        const std::string at = "step " + std::to_string(index);
        std::int64_t ms = 0;
        if (step.get_int("clock_ms", ms)) {
            h.now_ms = static_cast<std::uint64_t>(ms);
            continue;
        }
        if (step.find("restart") != nullptr) {
            h.restart();
            continue;
        }
        if (const JsonValue* list = step.find("tools_list")) {
            JsonValue holder;
            std::string tool_name, description;
            list->get_string("name", tool_name);
            list->get_string("description", description);
            const JsonValue* tool = h.tool(tool_name, holder);
            if (tool == nullptr) {
                problem += at + ": tools/list has no " + tool_name + "\n";
                continue;
            }
            std::string got_description;
            tool->get_string("description", got_description);
            if (got_description != description)
                problem += at + ": description: want " + quoted(description) + "\n        got  " +
                           quoted(got_description) + "\n";
            const JsonValue* want_schema = list->find("inputSchema");
            const JsonValue* got_schema = tool->find("inputSchema");
            if (want_schema == nullptr || got_schema == nullptr || !json_equal(*want_schema, *got_schema))
                problem += at + ": inputSchema: want " + (want_schema ? dump_json(*want_schema) : "?") +
                           "\n        got  " + (got_schema ? dump_json(*got_schema) : "(none)") + "\n";
            continue;
        }
        if (const JsonValue* plant = step.find("plant_ended_work")) {
            std::string ai, session, why;
            std::int64_t notice = 0, next_turn = 0;
            plant->get_string("as", ai);
            plant->get_string("session", session);
            plant->get_int("notice", notice);
            plant->get_int("next_turn", next_turn);
            if (!h.plant_ended_work(ai, session, static_cast<std::uint64_t>(notice), strings(plant->find("lines")),
                                    strings(plant->find("later")), static_cast<std::uint64_t>(next_turn), why)) {
                problem += at + ": cannot plant ended-work-" + std::to_string(notice) + ": " + why + "\n";
                break;   // every later step depends on the notice
            }
            continue;
        }
        std::string ai, session;
        step.get_string("as", ai);
        step.get_string("session", session);
        const JsonValue* args = step.find("call");
        const JsonValue* expect = step.find("expect");
        if (args == nullptr || expect == nullptr) {
            problem += at + ": malformed fixture step\n";
            continue;
        }
        const Answer got = h.call(ai, session, *args);
        const std::string diff = compare(*expect, got);
        if (!diff.empty()) problem += at + " (" + ai + "/" + session + " " + dump_json(*args) + "):\n" + diff;
    }
    report("own/" + name, problem);
}

// The notice that opens the next prompt, from v2's tracker. v1's id is the conversation's turn number; v2 numbers
// its own, so the id v2 gives is put in the expected block in place of v1's, and the rest is compared exactly.
void run_notice(const JsonValue& n) {
    namespace jobs = nexus::app::jobs;
    std::string name, block;
    std::int64_t v1_id = 0, repeat = 0;
    n.get_string("name", name);
    n.get_string("block", block);
    n.get_int("notice", v1_id);
    n.get_int("repeat", repeat);
    const JsonValue* structured = n.find("structured");
    if (structured == nullptr) {
        report("own/notice/" + name, "  v2's EndedWorkLine has no form for these lines (a sub-agent or task of the "
                                     "harness): want\n  " + quoted(block));
        return;
    }
    jobs::ManualClock clock(1797336000);
    jobs::MemoryAuditSink sink;
    jobs::AuditLog audit(clock, &sink);
    jobs::EndedWorkTracker tracker(clock, audit);
    const std::string session = "7";
    std::vector<jobs::EndedWorkLine> lines;
    bool crash = false;
    for (const auto& s : structured->array_val) {
        jobs::EndedWorkLine l;
        std::string outcome;
        std::int64_t pid = 0, at = 0, verified = 0;
        s.get_string("label", l.label);
        s.get_int("pid", pid);
        s.get_string("outcome", outcome);
        s.get_int("at_unix", at);
        s.get_int("verified_unix", verified);
        l.pid = pid;
        l.at_unix = at;
        l.verified_at_unix = verified;
        if (outcome == "ended") l.outcome = jobs::EndedOutcome::ended;
        else if (outcome == "finished_on_own") l.outcome = jobs::EndedOutcome::finished_on_own;
        else if (outcome == "asked_unknown") l.outcome = jobs::EndedOutcome::asked_unknown;
        else if (outcome == "left_running") l.outcome = jobs::EndedOutcome::left_running;
        else crash = true;
        if (!crash) lines.push_back(l);
    }
    std::string problem;
    const auto ok = [&](const jobs::Status& st, const char* what) {
        if (!st.ok()) problem += std::string("  ") + what + " failed: " + st.what + "\n";
    };
    std::uint64_t id = 0;
    std::string got;
    bool has = false;
    if (crash) {
        // A driver no server saw end: live when the engine went, and not adopted after.
        ok(tracker.start_session(session), "start_session");
        clock.set(1797335880);
        ok(tracker.restore_after_restart(), "restore_after_restart");
    } else {
        ok(tracker.start_session(session), "start_session");
        ok(tracker.note_session_ended(session, lines), "note_session_ended");
    }
    if (repeat == 1) {          // written, then nexus restarted before the driver confirmed it
        ok(tracker.write_notice(session, id, got, has), "write_notice");
        ok(tracker.restore_after_restart(), "restore_after_restart");
    } else if (repeat == 2) {   // written, then its driver ended before confirming it
        ok(tracker.write_notice(session, id, got, has), "write_notice");
        ok(tracker.start_session(session), "start_session");
        ok(tracker.note_session_ended(session, {}), "note_session_ended");
    }
    ok(tracker.write_notice(session, id, got, has), "write_notice");
    std::string want = block;
    const std::string v1_head = "ended-work-" + std::to_string(v1_id) + ",";
    if (const auto at = want.find(v1_head); has && at != std::string::npos)
        want.replace(at, v1_head.size(), "ended-work-" + std::to_string(id) + ",");
    if (!has) problem += "  no notice was written\n";
    else if (got != want) problem += "  block: want " + quoted(want) + "\n         got  " + quoted(got) + "\n";
    report("own/notice/" + name, problem);
}

}  // namespace

int main(int argc, char** argv) {
    const std::string path = argc > 1 ? argv[1] : NEXUS_OWN_FIXTURE;
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        std::printf("FAIL cannot read the fixture %s\n", path.c_str());
        return 125;
    }
    std::stringstream buffer;
    buffer << in.rdbuf();
    JsonValue doc;
    std::string why;
    if (!parse_json(buffer.str(), doc, why, true, 16u * 1024u * 1024u)) {
        std::printf("FAIL the fixture is not JSON: %s\n", why.c_str());
        return 125;
    }
    if (const JsonValue* scenarios = doc.find("scenarios"))
        for (const auto& s : scenarios->array_val) run_scenario(s);
    if (const JsonValue* notices = doc.find("notices"))
        for (const auto& n : notices->array_val) run_notice(n);
    std::printf("v1 parity own: %d passed, %d failed\n", g_passed, g_failed);
    return g_failed > 125 ? 125 : g_failed;
}
