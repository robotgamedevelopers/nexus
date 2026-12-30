// v1 parity, card `own`: nexus_own (declare, release by own-<n> or ended-work-<n>, list) and the ended-work notice,
// driven through v2's MCP surface (app/broker McpServer::handle_json) and the session's notice of ended work
// (app/drivers/ended_work.h EndedWorkNotice), compared with v1's behaviour as data: tests/fixtures/v1-parity/own/cases.json
// (its README cites the main source lines of each case).
//
// v2 numbers declarations over all AIs, forgets one that was released, and does not refuse a field beside the wrong action:
// those cases fail and are counted in expected-fail.tsv. Each case is a check (common/v1_check.h): exit 1
// when one fails, with what differed; 0 when v2 behaves as v1 did; 2 when the fixture cannot be read.
//
// Two adapter points name what a v2 port must expose, and are the only lines a port should need to touch here:
//   Harness::restart          a new McpServer and ledger over what the last one kept (app/engine/jobs_store.h StoredOwnedWork)
//   Harness::plant_ended_work a notice of ended work waiting for a conversation, which the broker reaches as the
//                             engine gives it (BrokerConfig::ended_work_list, release_ended_work)
// No real time, sockets, network or processes: the clock is the fixture's, and nothing is run.

#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "app/engine/jobs_store.h"
#include "app/jobs/jobs.h"
#include "ended_work.h"
#include "../common/v1_check.h"

#include <cstdio>
#include <fstream>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#ifndef NEXUS_OWN_FIXTURE
#error "NEXUS_OWN_FIXTURE must name tests/fixtures/v1-parity/own/cases.json"
#endif

namespace {

namespace drivers = nexus::app::drivers;
using nexus::app::broker::BrokerConfig;
using nexus::app::broker::CallerContext;
using nexus::app::broker::JsonKind;
using nexus::app::broker::JsonValue;
using nexus::app::broker::McpServer;
using nexus::app::broker::dump_json;
using nexus::app::broker::parse_json;

// Each scenario and notice is a case of its own (own/<name>, own/notice/<name>), one check each.
void report(const std::string& name, const std::string& problem) {
    v1p::Case c(name);
    CHECK_V1(problem.empty(), "\n" + problem);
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

// The v2 server under test, with the fixture's wall clock.
struct Harness {
    struct FixtureClock final : nexus::app::jobs::Clock {
        const std::uint64_t& ms;
        explicit FixtureClock(const std::uint64_t& at) : ms(at) {}
        std::int64_t now_seconds() override { return static_cast<std::int64_t>(ms / 1000); }
    };
    std::uint64_t now_ms = 0;
    FixtureClock clock{now_ms};
    nexus::app::jobs::MemoryOwnedStore kept;
    nexus::app::jobs::AuditLog audit{clock};
    std::unique_ptr<nexus::app::jobs::OwnedLedger> ledger;
    std::unique_ptr<nexus::app::engine::StoredOwnedWork> owned;
    std::unique_ptr<McpServer> server;
    std::int64_t next_id = 1;

    Harness() { make(); }

    void make() {
        server.reset();
        ledger = std::make_unique<nexus::app::jobs::OwnedLedger>(clock, audit, &kept);
        SETUP(ledger->load().ok(), "the ledger's store does not load");
        owned = std::make_unique<nexus::app::engine::StoredOwnedWork>(*ledger, clock);
        BrokerConfig cfg;
        cfg.owned_work = owned.get();
        cfg.directory.owner = "person";
        cfg.clock_ms = [this] { return now_ms; };
        cfg.ended_work_list = [this](const CallerContext& c) {
            std::vector<std::string> out;
            for (const auto& [session, p] : planted) {
                if (p.ai != c.ai_name) continue;
                for (auto& line : p.notice.listed(session)) out.push_back(std::move(line));
            }
            return out;
        };
        cfg.release_ended_work = [this](const CallerContext& c, const std::string& number, std::string& answer,
                                        std::string& why) {
            for (auto& [session, p] : planted) {
                std::vector<std::string> carried;
                if (p.ai != c.ai_name ||
                    !p.notice.release(drivers::EndedWorkNotice::number_of(number), carried, p.next_turn)) {
                    continue;
                }
                answer += (answer.empty() ? "" : "\n") + drivers::EndedWorkNotice::released(number, session, carried);
            }
            if (answer.empty()) why = drivers::EndedWorkNotice::none_waits(number);
            return !answer.empty();
        };
        server = std::make_unique<McpServer>(std::move(cfg));
    }

    // ADAPTER: a restart of the server over the same store.
    void restart() { make(); }

    // ADAPTER: put a notice of ended work, as v1's driver end leaves it, on conversation `session` of AI `ai`: its
    // id `notice`, its lines as sent, newer evidence seen while it was in flight (`later`), and the conversation's
    // next turn (the id of the notice that evidence becomes).
    struct Planted {
        std::string ai;
        drivers::EndedWorkNotice notice;
        std::uint64_t next_turn = 0;
    };
    std::map<std::string, Planted> planted;
    bool plant_ended_work(const std::string& ai, const std::string& session, std::uint64_t notice,
                          const std::vector<std::string>& lines, const std::vector<std::string>& later,
                          std::uint64_t next_turn, std::string& why) {
        (void)why;
        drivers::EndedWorkNotice n;
        n.lines = lines;
        n.id = notice;
        n.later = later;
        n.turn = later.empty() ? 0 : next_turn - 1;
        planted[session] = Planted{ai, std::move(n), next_turn};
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
        SETUP(args != nullptr && expect != nullptr, "own/" + name + " " + at + ": malformed fixture step");
        const Answer got = h.call(ai, session, *args);
        const std::string diff = compare(*expect, got);
        if (!diff.empty()) problem += at + " (" + ai + "/" + session + " " + dump_json(*args) + "):\n" + diff;
    }
    report("own/" + name, problem);
}

// The notice that opens the next prompt, from the code that writes it (app/drivers/ended_work.h): every line is made
// here from what the fixture says of each process, then the notice's lines and its block are compared exactly.
void run_notice(const JsonValue& n) {
    std::string name, block;
    std::int64_t v1_id = 0, repeat = 0;
    n.get_string("name", name);
    n.get_string("block", block);
    n.get_int("notice", v1_id);
    n.get_int("repeat", repeat);
    const std::string at = "2026-12-15T11:58:00Z", gone = "2026-12-15T11:58:05Z";  // at_unix, verified_unix
    std::vector<std::string> lines;
    std::string problem;
    if (const JsonValue* structured = n.find("structured")) {
        for (const auto& s : structured->array_val) {
            drivers::JobRow row;
            std::string outcome;
            std::int64_t pid = 0;
            s.get_string("label", row.name);
            s.get_int("pid", pid);
            s.get_string("outcome", outcome);
            row.pid = row.pgid = pid;
            row.job = true;
            drivers::Tracked before, after;
            drivers::EndPlan plan;
            if (outcome == "ended") {
                lines.push_back(drivers::gone_line(drivers::job_key(row), at, gone));
                continue;
            }
            if (outcome == "driver_unknown") {
                lines.push_back(drivers::unseen_end_line());
                continue;
            }
            if (outcome == "finished_on_own") before.push_back(row);
            else after.push_back(row);
            if (outcome == "asked_unknown") plan.targets.push_back(row);
            else if (outcome != "finished_on_own" && outcome != "left_running") problem += "  unknown outcome " + outcome + "\n";
            for (auto& line : drivers::ended_work_lines(before, after, plan, 1, at)) lines.push_back(std::move(line));
        }
    } else {
        // The fixture's own case: one named sub-agent whose driver nexus ended, two unnamed whose driver ended itself.
        lines = drivers::child_lines({"lint sweep"}, 1, true, at);
        for (auto& line : drivers::child_lines({}, 2, false, at)) lines.push_back(std::move(line));
    }
    drivers::EndedWorkNotice notice;
    notice.note(std::move(lines), static_cast<std::uint64_t>(v1_id));
    if (repeat != 0) {  // written, then nexus restarted (1), or its driver ended (2), before it was confirmed
        notice.turn = static_cast<std::uint64_t>(v1_id);
        notice.resend(static_cast<std::uint8_t>(repeat));
    }
    if (notice.lines != strings(n.find("lines"))) problem += "  the lines are not v1's\n";
    if (const std::string got = notice.block(); got != block) {
        problem += "  block: want " + quoted(block) + "\n         got  " + quoted(got) + "\n";
    }
    report("own/notice/" + name, problem);
}

}  // namespace

int main(int argc, char** argv) {
    v1p::card("v1_parity_own");
    // nexus_own does not keep its ledger across restarts as v1 does (row 1.9).
    v1p::expected_fail({
        {"own/how-to-stop-bounds", "nexus_own does not keep its ledger across restarts as v1 does"},
        {"own/field-pairing", "nexus_own does not keep its ledger across restarts as v1 does"},
        {"own/release-own", "nexus_own does not keep its ledger across restarts as v1 does"},
        {"own/per-ai-ids", "nexus_own does not keep its ledger across restarts as v1 does"},
    });
    const std::string path = argc > 1 ? argv[1] : NEXUS_OWN_FIXTURE;
    {
        std::ifstream in(path, std::ios::binary);
        SETUP(static_cast<bool>(in), "cannot read the fixture " + path);
        std::stringstream buffer;
        buffer << in.rdbuf();
        JsonValue doc;
        std::string why;
        SETUP(parse_json(buffer.str(), doc, why, true, 16u * 1024u * 1024u), "the fixture is not JSON: " + why);
        // Each scenario's Harness and each notice's tracker end with their function, before finish().
        if (const JsonValue* scenarios = doc.find("scenarios"))
            for (const auto& s : scenarios->array_val) run_scenario(s);
        if (const JsonValue* notices = doc.find("notices"))
            for (const auto& n : notices->array_val) run_notice(n);
    }
    return v1p::finish();
}
