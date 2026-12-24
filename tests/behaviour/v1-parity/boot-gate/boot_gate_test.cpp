// v1 parity, roadmap row 2.3 (t-sp-boot-gate): Grok, Antigravity and Muse wait for their session id before the first
// prompt, and history replayed on a session load is dropped. Codex is driven too (v2 already gates it), and Claude
// once, for contrast: it has no session-open request and v1 never made its first prompt wait.
//
// What v1.0.80 does, and where (the README beside this file has it in full):
//   - The first prompt waits for the session's id. drivers/rpc/nexus_rpc/backends.py acp() (2176-2299) and muse()
//     (2855-2913) await initialize, then session/new or session/load (Muse: session/start or session/resume) through
//     session() (578-590), and write session/prompt (turn/start) only after that answer: acp_prompt at 2299, muse_prompt
//     at 2913. codex() (1728-1792) does the same with thread/start or thread/resume. The id is the answer's: ACP
//     result.sessionId, or the id it loaded (backends.py:2256, "result.get('sessionId') or turn.resume"); Muse
//     result.session.sessionId (2888); Codex result.thread.id (1780).
//   - Each of those calls waits at most 45 s (driver.py:518, Rpc._call timeout=45). Late, the turn ends with the
//     harness error "The harness failed to start or returned an invalid or late RPC response (no answer to <method>
//     within 45 s)." (driver.py:1888-1899). A harness that dies first ends it with "The harness closed its RPC
//     stream." and how it ended (driver.py:386, 1860-1863, harness_ended 2017). The server sees the turn's error and
//     recovers the session (src/server/supervisor.cpp:1374-1388, recover 2679-2701).
//   - Replayed history is dropped. ACP session/load replays the whole conversation as notifications before its
//     answer; acp() hands each to capture_replay, which keeps only Grok's _x.ai/models/update and drops the rest
//     (backends.py:2195-2202, PR #506), then clears anything buffered (2240). Muse is asked not to replay:
//     session/resume with excludeItems true (2873, 2883). Codex the same with thread/resume excludeTurns true (1769).
//
// Every vendor process is a MockProcessHost stand-in (app/drivers/process.h) that answers in order, as a vendor CLI
// does: while its session-open request is held unanswered, what nexus writes after it waits behind it. No OS process,
// socket, clock or network is used; time is the now_ms argument. State goes only in this test's own working directory.
//
// Expected on v2 today (a172a85b1): Codex passes all but its 45 s deadline and excludeTurns; Claude's contrast passes;
// Grok, Antigravity and Muse fail most checks (sessions.cpp start_driver writes the prompt right after the open, and
// a load's replay lands in the open turn). The card uses common/v1_check.h: each scenario x harness is one case, every
// check is a CHECK_V1 (a FAIL line when it fails, never stopping at the first), a rig that will not open is a SETUP
// (exit 2, no PARITY line), and v1p::finish() prints the case lines and the PARITY line and exits 1 on any failure.

#include "sessions.h"
#include "json.h"

#include "../common/v1_check.h"
#include "../common/work_dir.h"

#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;
namespace fs = std::filesystem;

// Every check this suite makes; a run that made fewer or more is not a count to compare.
constexpr int kChecks = 81;

// The rig could not be set up: no check was made, so nothing is counted (a SETUP: exit 2, no PARITY line).
[[noreturn]] void setup_failed(const std::string& label, const std::string& why) {
    v1p::setup_failed(label + ": " + why, "rig", __FILE__, __LINE__);
}

// One v1 behaviour, counted.
void check(bool ok, const std::string& name, const std::string& why) { CHECK_V1(ok, name + ": " + why); }

const char* name_of(Harness h) {
    switch (h) {
        case Harness::Claude: return "claude";
        case Harness::Codex: return "codex";
        case Harness::Antigravity: return "antigravity";
        case Harness::Grok: return "grok";
        case Harness::Muse: return "muse";
        case Harness::Mock: return "mock";
    }
    return "?";
}

bool acp(Harness h) { return h == Harness::Grok || h == Harness::Antigravity; }

// The request that gives a turn's prompt to the harness, and the field in it that names the session.
std::string turn_method(Harness h) { return acp(h) ? "session/prompt" : "turn/start"; }
std::string session_field(Harness h) { return h == Harness::Codex ? "threadId" : "sessionId"; }

std::string in_quotes(const std::string& s) {
    std::string o = "\"";
    for (char c : s) {
        if (c == '\n') o += "\\n";
        else if (c == '"') o += "\\\"";
        else o += c;
    }
    return o + "\"";
}

// A JSON string literal, for the lines the stand-in vendor writes.
std::string js(const std::string& s) { return JsonValue(s).dump(); }

const std::string kPrompt = "boot gate example prompt";
const std::string kNewReply = "the new reply";
const std::string kOld = "old history";

// One turn line nexus wrote: its prompt text and the session it named.
struct TurnLine {
    std::string text;
    std::string session;
};

// A vendor CLI stand-in for one harness. It answers each request in the order written. With hold_open, the
// session-open request (session/new, session/load, session/start, session/resume, thread/start, thread/resume) is
// left unanswered until release(), and every request written after it waits behind it (backlog), as it would in a
// real vendor that reads its stdin in order.
struct Vendor {
    Harness h = Harness::Grok;
    std::string fresh_id;   // the id a new conversation gets
    bool hold_open = false;
    bool muse_top_level_id = false;  // setup only: v1's own fake harness (fake_harness.py:345-346) also sends it
    MockProcessHost* host = nullptr;

    std::vector<std::string> written;  // every line nexus wrote, in order
    std::vector<std::string> opens;    // the session-open methods
    std::vector<JsonValue> open_params;
    std::string session;               // the session the vendor has open ("" until the open is answered)
    bool held = false;
    std::uint64_t held_id = 0;
    std::string held_method;
    JsonValue held_params;
    std::vector<std::string> backlog;
    std::size_t turns = 0;

    static bool is_open(const std::string& m) {
        return m == "session/new" || m == "session/load" || m == "session/start" || m == "session/resume" ||
               m == "thread/start" || m == "thread/resume";
    }

    static std::string result(std::uint64_t id, const std::string& body) {
        return R"({"jsonrpc":"2.0","id":)" + std::to_string(id) + R"(,"result":)" + body + "}";
    }
    static std::string error(std::uint64_t id, const std::string& message) {
        return R"({"jsonrpc":"2.0","id":)" + std::to_string(id) + R"(,"error":{"code":-32602,"message":)" +
               js(message) + "}}";
    }

    // Whether an open request loads a stored conversation, and whether it asked the vendor not to replay it.
    static std::string loaded_id(const std::string& method, const JsonValue& p) {
        if (method == "session/load" || method == "session/resume") return p.get_str("sessionId").value_or("");
        if (method == "session/start") return p.get_str("sessionId").value_or("");  // v2's Muse load today
        if (method == "thread/resume") return p.get_str("threadId").value_or("");
        return "";
    }
    static bool asked_no_replay(const std::string& method, const JsonValue& p) {
        if (method == "session/resume") return p.get_bool("excludeItems").value_or(false);
        if (method == "thread/resume") return p.get_bool("excludeTurns").value_or(false);
        return false;  // ACP session/load always replays (the spec; fake_harness.py:354-360 replays 5000)
    }

    // The answer to a session-open request, with the replay a load sends before it.
    std::vector<std::string> answer_open(std::uint64_t id, const std::string& method, const JsonValue& p) {
        std::vector<std::string> out;
        const std::string loaded = loaded_id(method, p);
        const std::string sid = loaded.empty() ? fresh_id : loaded;
        const bool replay = !loaded.empty() && !asked_no_replay(method, p);
        if (replay && acp(h)) {
            auto upd = [&](const std::string& body) {
                out.push_back(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":)" + js(sid) +
                              R"(,"update":)" + body + "}}");
            };
            upd(R"({"sessionUpdate":"user_message_chunk","content":{"type":"text","text":"old prompt"}})");
            upd(R"({"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":")" + kOld + R"( 1"}})");
            upd(R"({"sessionUpdate":"tool_call","toolCallId":"old-call-1","kind":"subagent","title":"old child","status":"in_progress"})");
            upd(R"({"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":")" + kOld + R"( 2"}})");
            if (h == Harness::Grok) {
                const std::string n = R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"sessionId":)" + js(sid);
                out.push_back(n + R"(,"update":{"sessionUpdate":"subagent_spawned","subagent_id":"old-child-2","description":"old"}}})");
                out.push_back(n + R"(,"type":"subagent_started","subagentSessionId":"old-child-3","description":"old"}})");
                out.push_back(n + R"(,"type":"subagent_finished","subagentSessionId":"old-child-3","summary":"old result"}})");
            }
        } else if (replay && h == Harness::Muse) {
            const std::string n = R"({"jsonrpc":"2.0","method":")";
            out.push_back(n + R"(item/started","params":{"sessionId":)" + js(sid) +
                          R"(,"item":{"kind":"subagent","itemId":"old-sub","agentPath":"main/old/1","status":"inProgress","controlStatus":"running"}}})");
            out.push_back(n + R"(item/completed","params":{"sessionId":)" + js(sid) +
                          R"(,"item":{"kind":"agentMessage","itemId":"old-msg","turnId":"old-turn","status":"completed","text":")" +
                          kOld + R"("}}})");
        }
        session = sid;
        if (acp(h)) {
            // ACP: session/new answers the id; session/load answers with no id (the client knows it).
            out.push_back(result(id, loaded.empty() ? R"({"sessionId":)" + js(sid) + "}" : std::string("{}")));
        } else if (h == Harness::Muse) {
            // The recorded Muse 1.4.25 session object names its id sessionId (fixtures/muse-1.4.25-steer-wait.json),
            // the field v1 reads (backends.py:2888).
            std::string body = R"({"session":{"sessionId":)" + js(sid) + R"(,"status":"idle"},"viewCursor":"v1")";
            if (muse_top_level_id) body += R"(,"sessionId":)" + js(sid);
            out.push_back(result(id, body + "}"));
        } else {
            std::string thread = R"({"id":)" + js(sid);
            // Codex 0.167 sends a resumed thread's turns in this answer unless excludeTurns (backends.py:1766-1769).
            if (replay) thread += R"(,"turns":[{"id":"old","items":[{"type":"agentMessage","text":")" + kOld + R"("}]}])";
            out.push_back(result(id, R"({"thread":)" + thread + "}}"));
        }
        return out;
    }

    std::vector<std::string> answer(std::string_view line) {
        std::vector<std::string> out;
        JsonValue doc;
        if (!parse_json(line, doc).is_ok() || !doc.is_object()) return out;
        if (h == Harness::Claude) {
            if (doc.get_str("type").value_or("") != "user") return out;
            out.push_back(R"({"type":"system","subtype":"init","session_id":"claude-example-0001"})");
            out.push_back(R"({"type":"result","subtype":"success","is_error":false,"result":"ok"})");
            return out;
        }
        const auto method = doc.get_str("method").value_or("");
        const auto id = doc.get_u64("id");
        if (!id) return out;  // a notification (initialized): nothing to answer
        const JsonValue* params = doc.get("params");
        const JsonValue empty = JsonValue::object();
        const JsonValue& p = params ? *params : empty;
        if (method == "initialize") {
            out.push_back(result(*id, "{}"));
        } else if (is_open(method)) {
            opens.push_back(method);
            open_params.push_back(p);
            return answer_open(*id, method, p);
        } else if (method == turn_method(h)) {
            const auto named = p.get_str(session_field(h)).value_or("");
            if (named.empty() || named != session) {
                // The vendor knows no such session: the prompt is refused (audit 02 F-H2).
                out.push_back(error(*id, "Invalid params: unknown sessionId " + js(named)));
                return out;
            }
            const std::string n = std::to_string(++turns);
            if (acp(h)) {
                out.push_back(R"({"jsonrpc":"2.0","method":"session/update","params":{"sessionId":)" + js(session) +
                              R"(,"update":{"sessionUpdate":"agent_message_chunk","content":{"type":"text","text":")" +
                              kNewReply + R"("}}}})");
                out.push_back(result(*id, R"({"stopReason":"end_turn"})"));
            } else if (h == Harness::Codex) {
                const std::string tid = "t-" + n;
                out.push_back(result(*id, R"({"turn":{"id":")" + tid + R"("}})"));
                out.push_back(R"({"jsonrpc":"2.0","method":"turn/started","params":{"threadId":)" + js(session) +
                              R"(,"turn":{"id":")" + tid + R"("}}})");
                out.push_back(R"({"jsonrpc":"2.0","method":"item/agentMessage/delta","params":{"threadId":)" +
                              js(session) + R"(,"turnId":")" + tid + R"(","itemId":"m-)" + n + R"(","delta":")" +
                              kNewReply + R"("}})");
                out.push_back(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"threadId":)" + js(session) +
                              R"(,"turn":{"id":")" + tid + R"(","status":"completed"}}})");
            } else {
                const std::string tid = "mt-" + n;
                out.push_back(result(*id, R"({"turnId":")" + tid + R"("})"));
                out.push_back(R"({"jsonrpc":"2.0","method":"turn/completed","params":{"sessionId":)" + js(session) +
                              R"(,"turnId":")" + tid + R"(","terminal":"completed"}})");
            }
        } else if (method == "account/read") {
            // A signed-in, paid account, as each harness says it (v1's fake_harness.py answers its checks so).
            out.push_back(result(*id, h == Harness::Codex
                ? R"({"account":{"type":"chatgpt","email":"person@example.com","planType":"plus"},"requiresOpenaiAuth":true})"
                : R"({"state":"accountLogin","credentialRequired":true})"));
        } else if (method == "usage/refresh") {
            out.push_back(result(*id, R"({"subscriptionActive":true,"tierName":"Fixture"})"));
        } else if (method == "_x.ai/billing") {
            out.push_back(result(*id, R"({"subscription_tier":"SuperGrok","on_demand_enabled":false})"));
        } else {
            out.push_back(result(*id, "{}"));
        }
        return out;
    }

    // MockProcessHost's reply handler: every written line is recorded; a held open holds what follows it.
    std::vector<std::string> on_write(std::string_view line) {
        written.emplace_back(line);
        if (held) {
            backlog.emplace_back(line);
            return {};
        }
        if (hold_open && h != Harness::Claude) {
            JsonValue doc;
            if (parse_json(line, doc).is_ok() && doc.is_object()) {
                const auto method = doc.get_str("method").value_or("");
                const auto id = doc.get_u64("id");
                if (id && is_open(method)) {
                    held = true;
                    held_id = *id;
                    held_method = method;
                    const JsonValue* params = doc.get("params");
                    held_params = params ? *params : JsonValue::object();
                    opens.push_back(method);
                    open_params.push_back(held_params);
                    return {};
                }
            }
        }
        return answer(line);
    }

    // The held open is answered now (a load's replay first); the requests behind it stay held until flush().
    void release() {
        if (!held) return;
        hold_open = false;
        for (const auto& l : answer_open(held_id, held_method, held_params)) host->enqueue_stdout_all(l);
    }
    // The vendor answers the requests that waited behind the open, in order.
    void flush() {
        held = false;
        auto waiting = std::move(backlog);
        backlog.clear();
        for (const auto& w : waiting) {
            for (const auto& l : answer(w)) host->enqueue_stdout_all(l);
        }
    }

    std::vector<TurnLine> turn_lines() const {
        std::vector<TurnLine> out;
        for (const auto& w : written) {
            JsonValue doc;
            if (!parse_json(w, doc).is_ok() || !doc.is_object()) continue;
            if (h == Harness::Claude) {
                if (doc.get_str("type").value_or("") != "user") continue;
                const JsonValue* m = doc.get("message");
                out.push_back(TurnLine{m ? m->get_str("content").value_or("") : "", ""});
                continue;
            }
            if (doc.get_str("method").value_or("") != turn_method(h)) continue;
            const JsonValue* p = doc.get("params");
            const JsonValue* parts = p ? p->get(acp(h) ? "prompt" : "input") : nullptr;
            const auto* arr = parts ? parts->as_array() : nullptr;
            out.push_back(TurnLine{arr && !arr->empty() ? (*arr)[0].get_str("text").value_or("") : "",
                                   p ? p->get_str(session_field(h)).value_or("") : ""});
        }
        return out;
    }
};

// A stand-in for the engine's wall: it wraps the command, as the real one does (a non-admin Claude is refused
// unless its command was wrapped).
Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                         std::vector<int>&) {
    argv.insert(argv.begin(), {"/test/wall-exec", "--"});
    return Status::ok();
}

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::unique_ptr<MockProcessHost> host;
    std::unique_ptr<DriverSessionManager> mgr;
    Vendor vendor;
    std::uint64_t now = 1'000'000;
    std::string sid = "boot-gate";
    std::string home;

    ~Rig() {
        mgr.reset();
        host.reset();
        std::error_code ec;
        if (!home.empty()) fs::remove_all(home, ec);
    }

    bool open(Harness h, const std::string& case_name) {
        const fs::path dir = nexus::v1_parity::v1_parity_work_dir("boot-gate-" + case_name + "-" + name_of(h));
        std::error_code ec;
        fs::remove_all(dir, ec);
        fs::create_directories(dir, ec);
        if (ec) return false;
        fs::permissions(dir, fs::perms::owner_all, fs::perm_options::replace, ec);
        home = dir.string();
        if (!st::Store::open(mem, "boot-gate", st::OpenOptions{}, store).is_ok()) return false;
        vendor.h = h;
        vendor.fresh_id = std::string(name_of(h)) + "-session-new";
        host = std::make_unique<MockProcessHost>([this](std::string_view l) { return vendor.on_write(l); });
        vendor.host = host.get();
        if (!DriverSessionManager::open(*store, *host, "guid-boot-gate", home, mgr, {}, now).is_ok()) return false;
        mgr->set_wall_wrapper(pass_through_wall);
        SessionConfig cfg;
        cfg.session_id = sid;
        cfg.ai_name = "example-ai";
        cfg.harness = h;
        cfg.binary = "/bin/example-harness";
        cfg.account_home = home;
        cfg.project_dir = home;
        cfg.include_project_tools = false;
        return mgr->create_or_update_session(cfg).is_ok();
    }

    const SessionSnapshot& snap() const { return *mgr->session(sid); }
    Status poll(std::uint64_t step = 50) { return mgr->poll_session(sid, 0, now += step); }
    void polls(int n, std::uint64_t step = 50) {
        for (int i = 0; i < n; ++i) (void)poll(step);
    }
    // Polls until the session has no open turn and nothing queued (bounded: 40 polls of 50 ms).
    void settle() {
        for (int i = 0; i < 40; ++i) {
            (void)poll();
            if (snap().open_turn == 0 && snap().queue.empty()) return;
        }
    }
    // What the person is shown of the AI's replies: every AiText item and the growing block.
    std::string shown() const {
        std::string s;
        for (const auto& t : snap().transcript) {
            if (t.kind == SessionSnapshot::TranscriptItem::Kind::AiText) s += t.text;
        }
        return s + snap().growing_text;
    }
    std::size_t prompts_in_transcript() const {
        std::size_t n = 0;
        for (const auto& t : snap().transcript) {
            if (t.kind == SessionSnapshot::TranscriptItem::Kind::UserPrompt && t.text == kPrompt) ++n;
        }
        return n;
    }
    bool prompt_queued() const {
        for (const auto& q : snap().queue) {
            if (q.text == kPrompt) return true;
        }
        return false;
    }
    std::size_t prompt_lines() const {
        std::size_t n = 0;
        for (const auto& t : vendor.turn_lines()) {
            if (t.text.find(kPrompt) != std::string::npos) ++n;
        }
        return n;
    }
};

// The case one scenario x harness is: no spaces, as v1_check.h requires.
std::string case_name(const char* scenario, Harness h) { return std::string(scenario) + "/" + name_of(h); }

std::string label(const char* scenario, Harness h, const char* check) {
    return std::string(scenario) + " [" + name_of(h) + "] " + check;
}

// The prompt is either still waiting to be given, or it is in the transcript with the turn's error beside it:
// never silently gone.
bool prompt_kept(const Rig& r) {
    return r.prompt_queued() || (r.prompts_in_transcript() == 1 && r.snap().last_turn_errored);
}

// A: a prompt sent while the harness boots is given once, after the session id has come, and carries that id.
// v1: backends.py acp() 2218-2225 then acp_prompt 2299; muse() 2880-2913; codex() 1763-1792.
void prompt_waits_for_id(Harness h) {
    const char* sc = "prompt-waits-for-id";
    v1p::Case scope(case_name(sc, h));
    Rig r;
    if (!r.open(h, sc)) {
        setup_failed(label(sc, h, "rig"), "could not open the manager or create the session");
    }
    r.vendor.hold_open = true;
    const Status s = r.mgr->submit_prompt(r.sid, kPrompt, nullptr, false, r.now += 10);
    check(s.is_ok(), label(sc, h, "accepted while booting"), "submit_prompt refused: " + s.message());
    r.polls(2);
    check(r.prompt_lines() == 0, label(sc, h, "not given before the id"),
          std::to_string(r.prompt_lines()) + " prompt line(s) written before the session-open answer (v1 awaits it, "
          "backends.py:2218 / 2880 / 1763)");
    r.vendor.release();
    r.vendor.flush();
    r.settle();
    const auto lines = r.vendor.turn_lines();
    std::size_t given = 0;
    std::string named;
    for (const auto& t : lines) {
        if (t.text.find(kPrompt) != std::string::npos) {
            ++given;
            named = t.session;
        }
    }
    check(given == 1, label(sc, h, "given exactly once"), "given " + std::to_string(given) + " time(s)");
    check(given >= 1 && named == r.vendor.fresh_id, label(sc, h, "carries the id"),
          "the prompt named session " + in_quotes(named) + ", the harness answered " + in_quotes(r.vendor.fresh_id));
    check(r.snap().vendor_session_id == r.vendor.fresh_id, label(sc, h, "id recognised"),
          "vendor_session_id is " + in_quotes(r.snap().vendor_session_id) + " after the open answered " +
              in_quotes(r.vendor.fresh_id) + (h == Harness::Muse ? " (v1 reads result.session.sessionId, backends.py:2888)" : ""));
    check(r.prompts_in_transcript() == 1 && !r.snap().last_turn_errored, label(sc, h, "one turn, no error"),
          std::to_string(r.prompts_in_transcript()) + " prompt(s) in the transcript; last error " +
              in_quotes(r.snap().last_error_message));
}

// Claude, for contrast: it has no session-open request, and v1 hands the prompt stream to the SDK's query() at once
// (drivers/claude/src/main.ts:184-196). Nothing may make it wait.
void claude_does_not_wait() {
    const char* sc = "prompt-waits-for-id";
    v1p::Case scope(case_name(sc, Harness::Claude));
    Rig r;
    if (!r.open(Harness::Claude, sc)) {
        setup_failed(label(sc, Harness::Claude, "rig"), "could not open the manager or create the session");
    }
    const Status s = r.mgr->submit_prompt(r.sid, kPrompt, nullptr, false, r.now += 10);
    check(s.is_ok() && r.prompt_lines() == 1, label(sc, Harness::Claude, "given at once (contrast)"),
          "submit: " + s.message() + "; " + std::to_string(r.prompt_lines()) + " prompt line(s) written at submit");
}

// B: a boot that never completes is reported, after v1's 45 s and not before, and keeps the prompt.
// v1: driver.py:518 (timeout=45 per call), 1888-1899 (the harness error naming the call).
void boot_never_completes(Harness h) {
    const char* sc = "boot-never-completes";
    v1p::Case scope(case_name(sc, h));
    Rig r;
    if (!r.open(h, sc)) {
        setup_failed(label(sc, h, "rig"), "could not open the manager or create the session");
    }
    r.vendor.hold_open = true;
    (void)r.mgr->submit_prompt(r.sid, kPrompt, nullptr, false, r.now += 10);
    (void)r.poll(10);  // the open request is out by the end of this poll for every harness
    const std::uint64_t opened = r.now;
    (void)r.mgr->poll_session(r.sid, 0, r.now = opened + 44'000);
    check(!r.snap().last_turn_errored && r.snap().driver_alive, label(sc, h, "still waiting at 44 s"),
          "the boot was given up before v1's 45 s: " + in_quotes(r.snap().last_error_message));
    (void)r.mgr->poll_session(r.sid, 0, r.now = opened + 46'000);
    r.polls(3, 10);
    check(r.snap().last_turn_errored && !r.snap().last_error_message.empty(), label(sc, h, "reported after 45 s"),
          "no error is recorded 46 s after the open was written");
    check(!r.snap().driver_alive || r.snap().driver_down, label(sc, h, "not left ready"),
          "the driver is still alive and not down");
    check(prompt_kept(r), label(sc, h, "prompt kept"),
          "the prompt is neither queued nor shown with the turn's error (open turn " +
              std::to_string(r.snap().open_turn) + ")");
}

// C: the harness dies before its session id: reported, and the prompt is kept, never written to a dead boot.
// v1: driver.py:386 (closed stream), 1860-1863 and harness_ended 2017 (how it ended).
void dies_during_boot(Harness h) {
    const char* sc = "dies-during-boot";
    v1p::Case scope(case_name(sc, h));
    Rig r;
    if (!r.open(h, sc)) {
        setup_failed(label(sc, h, "rig"), "could not open the manager or create the session");
    }
    r.vendor.hold_open = true;
    (void)r.mgr->submit_prompt(r.sid, kPrompt, nullptr, false, r.now += 10);
    (void)r.poll(10);
    r.host->exit_all(1);
    r.polls(6, 10);
    check(r.prompt_lines() == 0, label(sc, h, "not given to a booting harness"),
          std::to_string(r.prompt_lines()) + " prompt line(s) written before any session id");
    check(r.snap().last_turn_errored && !r.snap().last_error_message.empty(), label(sc, h, "reported"),
          "no error is recorded for the harness that died while booting");
    check(!r.snap().driver_alive, label(sc, h, "driver ended"), "the dead driver is still called alive");
    check(prompt_kept(r), label(sc, h, "prompt kept"),
          "the prompt is neither queued nor shown with the turn's error");
}

// L: a session load's replayed history produces no output, no child and no turn, and the prompt waits for the
// load's answer. v1: backends.py:2195-2202 and 2240 (ACP drop), 2883 (Muse excludeItems), 1769 (Codex excludeTurns).
void load_replay_dropped(Harness h) {
    const char* sc = "load-replay-dropped";
    v1p::Case scope(case_name(sc, h));
    Rig r;
    if (!r.open(h, sc)) {
        setup_failed(label(sc, h, "rig"), "could not open the manager or create the session");
    }
    // Setup: a first driver opens a conversation, then exits between turns.
    const std::string stored = std::string(name_of(h)) + "-session-stored";
    r.vendor.fresh_id = stored;
    r.vendor.muse_top_level_id = true;
    (void)r.mgr->start_driver(r.sid);
    for (int i = 0; i < 8 && r.snap().vendor_session_id.empty(); ++i) (void)r.poll();
    r.host->exit_all(0);
    for (int i = 0; i < 8 && r.snap().driver_alive; ++i) (void)r.poll();
    if (r.snap().vendor_session_id != stored || r.snap().driver_alive || r.snap().driver_down) {
        setup_failed(label(sc, h, "setup"),
              "the stored conversation is " + in_quotes(r.snap().vendor_session_id) + ", driver alive " +
                  std::to_string(static_cast<int>(r.snap().driver_alive)) + ", down " +
                  std::to_string(static_cast<int>(r.snap().driver_down)));
    }
    r.vendor.muse_top_level_id = false;
    r.vendor.fresh_id = std::string(name_of(h)) + "-session-wrong";
    r.vendor.opens.clear();
    r.vendor.open_params.clear();
    const std::uint64_t turn_before = r.snap().next_turn;

    r.vendor.hold_open = true;
    (void)r.mgr->submit_prompt(r.sid, kPrompt, nullptr, false, r.now += 10);
    r.polls(2);
    // The load request, as v1 writes it.
    {
        const std::string want = acp(h) ? "session/load" : h == Harness::Muse ? "session/resume" : "thread/resume";
        const std::string got = r.vendor.opens.empty() ? "" : r.vendor.opens.back();
        const JsonValue* p = r.vendor.open_params.empty() ? nullptr : &r.vendor.open_params.back();
        bool ok = got == want && p && Vendor::loaded_id(got, *p) == stored;
        std::string why = "want " + want + " of " + in_quotes(stored) + ", got " + (got.empty() ? "none" : got);
        if (ok && h == Harness::Muse) {
            ok = p->get_bool("excludeItems").value_or(false);
            why = "session/resume without excludeItems true (backends.py:2873)";
        } else if (ok && h == Harness::Codex) {
            ok = p->get_bool("excludeTurns").value_or(false);
            why = "thread/resume without excludeTurns true (backends.py:1769)";
        }
        check(ok, label(sc, h, "load asks as v1"), why);
    }
    check(r.prompt_lines() == 0, label(sc, h, "not given before the load answer"),
          std::to_string(r.prompt_lines()) + " prompt line(s) written while the load was unanswered");

    // The load's replay and answer come; the requests behind it are not yet answered.
    r.vendor.release();
    (void)r.poll();
    check(r.shown().find(kOld) == std::string::npos, label(sc, h, "replay shows nothing"),
          "replayed history shown: " + in_quotes(r.shown()));
    check(r.snap().child_count == 0, label(sc, h, "replay starts no child"),
          std::to_string(r.snap().child_count) + " child agent(s) counted from the replay");

    r.vendor.flush();
    r.settle();
    check(r.snap().next_turn == turn_before + 1 && r.snap().open_turn == 0 && r.snap().queue.empty(),
          label(sc, h, "one turn for one prompt"),
          "turns opened " + std::to_string(r.snap().next_turn - turn_before) + ", open " +
              std::to_string(r.snap().open_turn) + ", queued " + std::to_string(r.snap().queue.size()));
    // v2 shows no Muse reply text at all (not this row), so for Muse only the absence of the replay is checked.
    const std::string shown = r.shown();
    const bool reply_ok = h == Harness::Muse ? shown.find(kOld) == std::string::npos
                                             : shown == kNewReply && r.prompt_lines() == 1;
    check(reply_ok && r.snap().vendor_session_id == stored, label(sc, h, "the reply is the new one"),
          "shown " + in_quotes(shown) + ", " + std::to_string(r.prompt_lines()) + " prompt line(s), session " +
              in_quotes(r.snap().vendor_session_id));
}

} // namespace

int main() {
    v1p::card("v1_parity_boot_gate");
    // The cases v2 fails today (row 2.3), measured with parity on at the merge of v2 0370a6652. Exact: a case that
    // starts to pass must come off, and a new failing case must be named here.
    v1p::expected_fail({
        {"prompt-waits-for-id/grok", "the prompt is written right after session/new, before the session id"},
        {"prompt-waits-for-id/antigravity", "the prompt is written right after session/new, before the session id"},
        {"prompt-waits-for-id/muse", "the prompt is written before session/start answers; Muse's id is never read"},
        {"boot-never-completes/grok", "no 45 s boot deadline: no error, the driver left ready, the prompt lost"},
        {"boot-never-completes/antigravity", "no 45 s boot deadline: no error, the driver left ready, the prompt lost"},
        {"boot-never-completes/muse", "no 45 s boot deadline: no error, the driver left ready, the prompt lost"},
        {"boot-never-completes/codex", "Codex gives up at 30 s, not v1's 45 s"},
        {"dies-during-boot/grok", "the prompt is written before any session id"},
        {"dies-during-boot/antigravity", "the prompt is written before any session id"},
        {"dies-during-boot/muse", "the prompt is written before any session id"},
        {"load-replay-dropped/grok", "the prompt goes before the load answer; the replay is shown and starts a child"},
        {"load-replay-dropped/antigravity", "the prompt goes before the load answer; the replay is shown and starts a child"},
        {"load-replay-dropped/muse", "Muse loads with session/start, not session/resume with excludeItems; the prompt goes first"},
        {"load-replay-dropped/codex", "Codex resumes without excludeTurns"},
    });
    const Harness gated[] = {Harness::Grok, Harness::Antigravity, Harness::Muse, Harness::Codex};
    for (Harness h : gated) prompt_waits_for_id(h);
    claude_does_not_wait();
    for (Harness h : gated) boot_never_completes(h);
    for (Harness h : gated) dies_during_boot(h);
    for (Harness h : gated) load_replay_dropped(h);
    // Every Rig is torn down by now (each lives in its scenario). A run that made fewer or more checks is the card's
    // own fault, not a count to compare.
    SETUP(v1p::state().checks == kChecks,
          "boot-gate: " + std::to_string(v1p::state().checks) + " checks made, want " + std::to_string(kChecks));
    return v1p::finish();
}
