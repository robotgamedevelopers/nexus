// v1 parity, card "timers": timed messages (at, in, every with key; replace by key; at most 30 days ahead; missed
// repeats come as one; scheduled; cancel; the wake turn's text), driven through v2's MCP surface on a fake clock.
//
// The cases are data: tests/fixtures/v1-parity/timers/cases.json, v1's behaviour at main 01058c7a (its README cites
// the source line each case comes from). A native broker adapter connects the fake clock and bus to MCP.

#include "app/broker/bus_timer_port.h"
#include "app/broker/json.h"
#include "app/broker/mcp_server.h"
#include "bus.h"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#ifndef NEXUS_TIMERS_FIXTURE
#define NEXUS_TIMERS_FIXTURE "tests/fixtures/v1-parity/timers/cases.json"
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
namespace bus = nexus::app::bus;

int g_checks = 0;
int g_failed = 0;
bool current_v1 = false;

std::string clip(const std::string& s, std::size_t n = 600) { return s.size() <= n ? s : s.substr(0, n) + "...(cut)"; }

void fail(const std::string& where, const std::string& what) {
    ++g_failed;
    std::fprintf(stderr, "FAIL %s\n  %s\n", where.c_str(), what.c_str());
}

void check(bool ok, const std::string& where, const std::string& what) {
    ++g_checks;
    if (!ok) fail(where, what);
}

// ---- the fake clock's times: "YYYY-MM-DDTHH:MM:SSZ" (as the fixture writes them) to Unix ms

std::int64_t days_from_civil(std::int64_t y, unsigned m, unsigned d) {
    y -= m <= 2;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

std::optional<std::uint64_t> utc_ms(const std::string& s) {
    unsigned y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
    if (std::sscanf(s.c_str(), "%4u-%2u-%2uT%2u:%2u:%2uZ", &y, &mo, &d, &h, &mi, &se) != 6) return std::nullopt;
    const std::int64_t days = days_from_civil(y, mo, d);
    return static_cast<std::uint64_t>((days * 86400 + h * 3600 + mi * 60 + se) * 1000);
}

// ---- placeholders: {wN} a wake id, bound for the scenario; {MARK...} a 32-hex mark, bound for one text

using Vars = std::map<std::string, std::string>;

bool id_char(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || c == '-'; }
bool hex_char(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }

// Fills the bound placeholders of `s` ({wN} only); false if one is unbound.
bool fill(const std::string& s, const Vars& vars, std::string& out) {
    out.clear();
    for (std::size_t i = 0; i < s.size();) {
        if (s[i] == '{') {
            const auto close = s.find('}', i);
            if (close != std::string::npos) {
                const std::string name = s.substr(i + 1, close - i - 1);
                if (!name.empty() && name[0] == 'w') {
                    const auto it = vars.find(name);
                    if (it == vars.end()) return false;
                    out += it->second;
                    i = close + 1;
                    continue;
                }
            }
        }
        out += s[i++];
    }
    return true;
}

// Matches `got` against `want` with placeholders; binds new {wN} into `vars` only when the whole text matches.
bool matches(const std::string& want, const std::string& got, Vars& vars, bool prefix_only = false) {
    Vars bound = vars;
    Vars marks;
    std::size_t g = 0;
    for (std::size_t w = 0; w < want.size();) {
        if (want[w] == '{') {
            const auto close = want.find('}', w);
            const std::string name = close == std::string::npos ? std::string() : want.substr(w + 1, close - w - 1);
            if (!name.empty() && (name[0] == 'w' || name.rfind("MARK", 0) == 0)) {
                Vars& scope = name[0] == 'w' ? bound : marks;
                const auto it = scope.find(name);
                if (it != scope.end()) {
                    if (got.compare(g, it->second.size(), it->second) != 0) return false;
                    g += it->second.size();
                } else if (name[0] == 'w') {
                    if (got.compare(g, 3, "nw-") != 0) return false;
                    std::size_t e = g + 3;
                    while (e < got.size() && id_char(got[e])) ++e;
                    while (e > g + 3 && got[e - 1] == '-') --e;
                    if (e == g + 3) return false;
                    scope[name] = got.substr(g, e - g);
                    g = e;
                } else {
                    std::size_t e = g;
                    while (e < got.size() && e - g < 32 && hex_char(got[e])) ++e;
                    if (e - g != 32) return false;
                    scope[name] = got.substr(g, 32);
                    g = e;
                }
                w = close + 1;
                continue;
            }
        }
        if (g >= got.size() || got[g] != want[w]) return false;
        ++g;
        ++w;
    }
    if (!prefix_only && g != got.size()) return false;
    vars = bound;
    return true;
}

// ---- the v2 world one scenario runs in

// A timed message is the server's to keep (v1: src/server/drivers.cpp:3228); nothing of it goes to nova-bus.
class RecordingRunner final : public ProcessRunner {
public:
    std::vector<std::vector<std::string>> argvs;
    CommandOutput run(const CommandSpec& spec, int, std::string_view) override {
        argvs.push_back(spec.argv);
        CommandOutput out;
        out.spawn_error = "behaviour test: no host process runs here";
        return out;
    }
};

// Delivers a turn unless its AI is in one (never inside a turn: v1 src/sync/notes.cpp:303 wakeStep).
class RecordingSink final : public bus::WakeSink {
public:
    std::map<std::uint64_t, bool> busy;
    std::vector<bus::WakeDeliveryRequest> delivered;
    bus::WakeDeliveryOutcome deliver(const bus::WakeDeliveryRequest& req) override {
        if (busy[req.session_id])
            return bus::WakeDeliveryOutcome{bus::WakeDeliveryOutcome::Kind::BusyRetryLater, {}, "in a turn"};
        delivered.push_back(req);
        return bus::WakeDeliveryOutcome{bus::WakeDeliveryOutcome::Kind::AcceptedInTurn,
                                        "vt-" + std::to_string(req.expected_attempt), {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedAccepted;
    }
};

struct CallResult {
    bool is_error = false;
    std::string text;
};

class World {
public:
    World(const std::vector<std::string>& ais, std::uint64_t start_ms, bool bridge)
        : clock_(start_ms), bus_(store_, clock_, scanner_, sink_), timer_port_(bus_), mcp_(make_config(bridge)) {
        if (!bus_.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4", "000000000000000a").ok) setup_ok = false;
        for (const auto& ai : ais) {
            std::uint64_t sid = 0;
            if (!bus_.add_ai(ai).ok || !bus_.open_session(ai, sid).ok) setup_ok = false;
            sessions_[ai] = sid;
        }
    }

    bool setup_ok = true;

    CallResult call(const std::string& ai, const std::string& tool, const JsonValue& args) {
        CallerContext caller;
        caller.ai_name = ai;
        caller.owner = "glenn";
        caller.workspace_org = "robotgamedevelopers";
        caller.session_id = "tab-" + ai + "-1";
        const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(++rpc_id_) +
                                ",\"method\":\"tools/call\",\"params\":{\"name\":\"" + tool +
                                "\",\"arguments\":" + dump_json(args) + "}}";
        const std::string reply = mcp_.handle_json(caller, rpc);
        CallResult r;
        JsonValue doc;
        std::string why;
        if (!parse_json(reply, doc, why)) return CallResult{true, "unparsable reply: " + reply};
        if (const JsonValue* e = doc.find("error")) {
            r.is_error = true;
            e->get_string("message", r.text);
            return r;
        }
        const JsonValue* res = doc.find("result");
        if (!res) return CallResult{true, "no result: " + reply};
        res->get_bool("isError", r.is_error);
        const JsonValue* content = res->find("content");
        if (content && content->is_array() && !content->array_val.empty())
            content->array_val[0].get_string("text", r.text);
        serve();   // a send or a cancel can change what is due
        return r;
    }

    JsonValue tools_list() {
        CallerContext caller;
        caller.ai_name = "ada";
        caller.owner = "glenn";
        caller.workspace_org = "robotgamedevelopers";
        caller.session_id = "tab-ada-1";
        JsonValue doc;
        std::string why;
        // Each request its own id: the server refuses an id it has seen in a session (a replay).
        const std::string rpc = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(++rpc_id_) + ",\"method\":\"tools/list\"}";
        (void)parse_json(mcp_.handle_json(caller, rpc), doc, why);
        return doc;
    }

    void set_clock(std::uint64_t ms) {
        clock_.set(ms);
        serve();
    }

    void turn(const std::string& ai, bool open) {
        const std::uint64_t sid = sessions_[ai];
        bus::DriverSessionState st;
        st.driver_running = true;
        st.turn_open = open;
        st.last_turn_at_ms = clock_.now_ms();
        sink_.busy[sid] = open;
        bus_.on_driver_state(sid, st);
        if (!open) serve();
    }

    // The turns delivered to `ai` since the last ask, in order.
    std::vector<std::string> take_turns(const std::string& ai) {
        const std::uint64_t sid = sessions_[ai];
        std::vector<std::string> out;
        std::size_t& seen = seen_[ai];
        for (; seen < sink_.delivered.size(); ++seen)
            if (sink_.delivered[seen].session_id == sid) out.push_back(sink_.delivered[seen].prompt);
        return out;
    }

    const RecordingRunner& runner() const { return runner_; }
    std::vector<bus::ScheduledWake> pending() const { return bus_.snapshot().wakes; }

private:
    BrokerConfig make_config(bool bridge) {
        BrokerConfig cfg;
        cfg.directory.owner = "glenn";
        cfg.directory.enable_host_nova_bridge = bridge;
        cfg.clock_ms = [this] { return clock_.now_ms(); };
        cfg.process_runner = &runner_;
        cfg.timer_port = &timer_port_;
        return cfg;
    }

    void serve() {
        (void)bus_.tick();
        (void)bus_.dispatch_all();
    }

    bus::ManualClock clock_;
    bus::MemoryStoreBackend store_;
    bus::BuiltinSecretScanner scanner_;
    RecordingSink sink_;
    RecordingRunner runner_;
    bus::BusEngine bus_;
    nexus::app::broker::BusTimerPort timer_port_;
    McpServer mcp_;
    std::map<std::string, std::uint64_t> sessions_;
    std::map<std::string, std::size_t> seen_;
    int rpc_id_ = 0;
};

// ---- steps

std::string str_of(const JsonValue* v) { return v && v->is_string() ? v->string_val : std::string(); }

// Copies args, filling bound {wN} and {i} in every string; false if a {wN} is unbound.
bool fill_args(const JsonValue& in, const Vars& vars, int i, JsonValue& out) {
    out = JsonValue::make_object();
    for (const auto& [k, v] : in.object_val) {
        if (!v.is_string()) {
            out.set(k, v);
            continue;
        }
        std::string s = v.string_val;
        for (std::size_t at; i > 0 && (at = s.find("{i}")) != std::string::npos;) s.replace(at, 3, std::to_string(i));
        std::string filled;
        if (!fill(s, vars, filled)) return false;
        out.set(k, JsonValue::make_string(filled));
    }
    return true;
}

void run_call(World& world, const JsonValue& step, Vars& vars, const std::string& where, int i) {
    const JsonValue* c = step.find("call");
    const JsonValue* expect = step.find("expect");
    JsonValue args;
    if (!c || !expect || !c->find("args") || !fill_args(*c->find("args"), vars, i, args)) {
        check(false, where, "not run: an id it names was never given (an earlier send failed), or the step is malformed");
        return;
    }
    std::int64_t body_fill = 0;
    if (step.get_int("body_fill", body_fill)) args.set("body", JsonValue::make_string(std::string(body_fill, 'x')));
    const CallResult r = world.call(str_of(c->find("as")), str_of(c->find("tool")), args);
    bool want_error = false;
    expect->get_bool("isError", want_error);
    std::string want, prefix;
    const bool exact = expect->get_string("text", want);
    expect->get_string("prefix", prefix);
    // main 984a1acd4 removed the per-author count cap after 01058c7a.
    // Keep the frozen refusal identifiable and exercise the entire successful
    // MCP receipt and persisted queue instead. A refusal must fail this test.
    if (current_v1 && where == "pending-limit step 4" && want_error && exact &&
        want == "You have 50 timed messages pending, the most one AI may have; cancel one "
                "(nexus_bus_status scheduled lists them) or wait for one to be delivered.") {
        std::puts("   current v1 984a1acd4: the 51st timed message is accepted (01058c7a refused it)");
        const std::string receipt =
            "Scheduled {w51} for 2026-12-03T19:00:00Z, to yourself. It arrives as a turn then (never inside one). "
            "nexus_bus_status scheduled lists it; cancel with id {w51} takes it back.";
        check(!r.is_error && matches(receipt, r.text, vars), where, "expected " + receipt + ", got " + clip(r.text));
        const auto wakes = world.pending();
        bool saved = false;
        for (const auto& wake : wakes) {
            if (wake.id == vars["w51"] && wake.author_ai == "ada" && wake.subject == "One more" &&
                wake.due_at_ms == utc_ms("2026-12-03T19:00:00Z")) saved = true;
        }
        check(wakes.size() == 51 && saved, where, "the 51st message must persist alongside the previous 50");
        return;
    }
    const bool text_ok = exact ? matches(want, r.text, vars) : matches(prefix, r.text, vars, true);
    check(r.is_error == want_error && text_ok, where,
          std::string("expected ") + (want_error ? "a refusal" : "an answer") + ":\n    " + clip(exact ? want : prefix + "...") +
              "\n  got " + (r.is_error ? "a refusal" : "an answer") + ":\n    " + clip(r.text));
}

void run_turns(World& world, const JsonValue& step, Vars& vars, const std::string& where) {
    const JsonValue* t = step.find("turns");
    const std::string ai = str_of(t ? t->find("ai") : nullptr);
    const JsonValue* texts = t ? t->find("texts") : nullptr;
    const std::vector<std::string> got = world.take_turns(ai);
    if (!texts || !texts->is_array()) {
        check(false, where, "malformed turns step");
        return;
    }
    bool ok = got.size() == texts->array_val.size();
    for (std::size_t k = 0; ok && k < got.size(); ++k) ok = matches(texts->array_val[k].string_val, got[k], vars);
    std::string what = "expected " + std::to_string(texts->array_val.size()) + " turn(s) for " + ai;
    for (const auto& w : texts->array_val) what += "\n    want: " + clip(w.string_val, 400);
    what += "\n  got " + std::to_string(got.size());
    for (const auto& g : got) what += "\n    got:  " + clip(g, 400);
    check(ok, where, what);
}

void run_tools_list(World& world, const JsonValue& step, const std::string& where) {
    const JsonValue* t = step.find("tools_list");
    const std::string tool = str_of(t ? t->find("tool") : nullptr);
    const JsonValue doc = world.tools_list();
    const JsonValue* res = doc.find("result");
    const JsonValue* tools = res ? res->find("tools") : nullptr;
    const JsonValue* spec = nullptr;
    if (tools && tools->is_array())
        for (const auto& x : tools->array_val)
            if (str_of(x.find("name")) == tool) spec = &x;
    if (!spec) {
        check(false, where, tool + " is not listed");
        return;
    }
    const JsonValue* schema = spec->find("inputSchema");
    const JsonValue* props = schema ? schema->find("properties") : nullptr;
    if (const JsonValue* want = t->find("properties")) {
        for (const auto& [name, pattern] : want->object_val) {
            const JsonValue* p = props ? props->find(name) : nullptr;
            const std::string got = p ? str_of(p->find("pattern")) : std::string();
            check(p != nullptr && got == pattern.string_val, where + " " + tool + "." + name,
                  "expected property " + name + " with pattern " + pattern.string_val +
                      (p ? ", got pattern '" + got + "'" : ", it is missing"));
        }
    }
    if (const JsonValue* want = t->find("action_enum_includes")) {
        const JsonValue* action = props ? props->find("action") : nullptr;
        const JsonValue* en = action ? action->find("enum") : nullptr;
        for (const auto& member : want->array_val) {
            bool found = false;
            if (en && en->is_array())
                for (const auto& e : en->array_val) found = found || e.string_val == member.string_val;
            check(found, where + " " + tool + ".action", "expected action '" + member.string_val + "' in its enum");
        }
    }
    if (const JsonValue* want = t->find("description_contains")) {
        const std::string desc = str_of(spec->find("description"));
        for (const auto& phrase : want->array_val)
            check(desc.find(phrase.string_val) != std::string::npos, where + " " + tool + ".description",
                  "expected the phrase '" + phrase.string_val + "'");
    }
}

void run_scenario(const JsonValue& sc, const std::vector<std::string>& ais, std::uint64_t start_ms) {
    const std::string id = str_of(sc.find("id"));
    std::printf("-- %s\n", id.c_str());
    // The fixture describes native timer tools. The optional host bridge
    // also accepts outside IDs for "show" (ssh_github.cpp), so its shared
    // status tool cannot restrict every id to the native pattern. Check
    // the exact native schema and exercise all operations with the bridge
    // enabled so an accidental host call is still observable.
    World world(ais, start_ms, /*bridge=*/id != "schema");
    check(world.setup_ok, id, "the v2 bus would not set up the scenario's AIs");
    Vars vars;
    const JsonValue* steps = sc.find("steps");
    if (!steps || !steps->is_array()) return;
    int n = 0;
    for (const auto& step : steps->array_val) {
        const std::string where = id + " step " + std::to_string(++n);
        if (const JsonValue* c = step.find("clock")) {
            const auto ms = utc_ms(c->string_val);
            if (ms) world.set_clock(*ms);
            else check(false, where, "bad clock " + c->string_val);
        } else if (const JsonValue* t = step.find("turn")) {
            world.turn(str_of(t->find("ai")), str_of(t->find("state")) == "open");
        } else if (step.find("turns")) {
            run_turns(world, step, vars, where);
        } else if (step.find("tools_list")) {
            run_tools_list(world, step, where);
        } else if (step.find("call")) {
            std::int64_t repeat = 0;
            if (step.get_int("repeat", repeat)) {
                for (int i = 1; i <= repeat; ++i) run_call(world, step, vars, where + " #" + std::to_string(i), i);
            } else {
                run_call(world, step, vars, where, 0);
            }
        } else {
            check(false, where, "unknown step kind");
        }
    }
    // A timed message never leaves through nova-bus (v1 keeps it in the server's notes).
    for (const auto& argv : world.runner().argvs) {
        std::string line;
        for (const auto& a : argv) line += a + " ";
        check(false, id, "a timed-message call reached a host process: " + clip(line, 200));
    }
}

} // namespace

int main(int argc, char** argv) {
    current_v1 = argc > 1 && std::string(argv[1]) == "--current-v1";
    const int file_arg = current_v1 ? 2 : 1;
    const std::string path = argc > file_arg ? argv[file_arg] : NEXUS_TIMERS_FIXTURE;
    std::ifstream in(path, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    JsonValue doc;
    std::string why;
    if (!in || !parse_json(ss.str(), doc, why)) {
        std::fprintf(stderr, "cannot read the fixture %s: %s\n", path.c_str(), why.c_str());
        return 2;
    }
    std::vector<std::string> ais;
    if (const JsonValue* a = doc.find("ais"))
        for (const auto& x : a->array_val) ais.push_back(x.string_val);
    std::string start;
    if (const JsonValue* c = doc.find("clock")) c->get_string("start", start);
    const auto start_ms = utc_ms(start);
    if (!start_ms || ais.empty()) {
        std::fprintf(stderr, "the fixture names no clock start or no AIs\n");
        return 2;
    }
    if (const JsonValue* scs = doc.find("scenarios"))
        for (const auto& sc : scs->array_val) run_scenario(sc, ais, *start_ms);
    std::printf("v1 parity, timers: %d of %d checks passed\n", g_checks - g_failed, g_checks);
    return g_failed == 0 ? 0 : 1;
}
