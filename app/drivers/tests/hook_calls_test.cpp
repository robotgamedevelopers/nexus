// The admin AI's shell guards in the drivers (hook_calls.h): Claude's hook registration and hook_callback wire, the
// ledger of calls a driver asked, and a session on the mock process host: an admin or walled Claude registers the
// hook, each call goes to the judge once, its answer is written once and only to the launch that asked.
// Unit: the mock host; no clock, process, socket or file.

#include "agent_requests.h"
#include "sessions.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <vector>

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

namespace {

int g_checks = 0;
int g_failed = 0;
#define CHECK(expr)                                                                       \
    do {                                                                                  \
        ++g_checks;                                                                       \
        if (!(expr)) {                                                                    \
            ++g_failed;                                                                   \
            std::fprintf(stderr, "%s:%d: CHECK FAILED: %s\n", __FILE__, __LINE__, #expr); \
        }                                                                                 \
    } while (0)

std::string hook_line(const std::string& request_id, const std::string& command,
                      const std::string& callback = std::string(kGuardHookCallbackId)) {
    return R"({"type":"control_request","request_id":")" + request_id +
           R"(","request":{"subtype":"hook_callback","callback_id":")" + callback +
           R"(","input":{"session_id":"s","hook_event_name":"PreToolUse","tool_name":"Bash","tool_input":{"command":)" +
           JsonValue(command).dump() + R"(},"cwd":"/w/rowan"},"tool_use_id":"toolu_1"}})";
}

void test_wire() {
    // Fail closed: onFailure "block" (no answer, or one that does not read, refuses the call), above nexus's deadline.
    CHECK(claude_guard_hooks().dump() ==
          R"({"PreToolUse":[{"hookCallbackIds":["nexus_admin_guards"],"onFailure":"block","timeout":30}]})");
    CHECK(claude_guard_hooks(GuardHooks::LaterWork).dump() ==
          R"({"PreToolUse":[{"hookCallbackIds":["nexus_admin_guards"],"matcher":"CronCreate|RemoteTrigger","onFailure":"block","timeout":30}]})");
    CHECK(claude_holds_guard_hooks("2.1.322") && claude_holds_guard_hooks("2.1.400") && claude_holds_guard_hooks("2.2.0") &&
          claude_holds_guard_hooks("3.0.0"));
    CHECK(!claude_holds_guard_hooks("2.1.321") && !claude_holds_guard_hooks("1.9.999") && !claude_holds_guard_hooks("") &&
          !claude_holds_guard_hooks("unknown"));

    JsonValue doc;
    CHECK(parse_json(hook_line("req-7", "ssh root@h"), doc).is_ok());
    HookCall call;
    CHECK(take_claude_hook_callback(doc, call));
    CHECK(call.request_id == "req-7" && call.tool_name == "Bash" && call.cwd == "/w/rowan");
    CHECK(call.command.has_value() && *call.command == "ssh root@h");

    CHECK(!call.foreign);
    // Another callback: taken, foreign (nothing else answers it; it is refused). Another subtype or type: read on.
    CHECK(parse_json(hook_line("req-8", "ls", "hook_0"), doc).is_ok());
    CHECK(take_claude_hook_callback(doc, call) && call.foreign && call.request_id == "req-8");
    CHECK(parse_json(R"({"type":"control_request","request_id":"r","request":{"subtype":"can_use_tool","tool_name":"Bash"}})", doc).is_ok());
    CHECK(!take_claude_hook_callback(doc, call));
    CHECK(parse_json(R"({"type":"assistant","message":{}})", doc).is_ok());
    CHECK(!take_claude_hook_callback(doc, call));
    // A tool whose input has no command (Read, Write): taken, with none.
    CHECK(parse_json(R"({"type":"control_request","request_id":"r9","request":{"subtype":"hook_callback","callback_id":"nexus_admin_guards","input":{"tool_name":"Read","tool_input":{"file_path":"/x"}}}})", doc).is_ok());
    CHECK(take_claude_hook_callback(doc, call) && call.request_id == "r9" && !call.command.has_value());
    CHECK(call.paths.size() == 1 && call.paths[0].first == "file_path" && call.paths[0].second == "/x" && !call.durable);
    CHECK(parse_json(R"({"type":"control_request","request_id":"r10","request":{"subtype":"hook_callback","callback_id":"nexus_admin_guards","input":{"tool_name":"CronCreate","tool_input":{"cron":"0 8 * * *","durable":true}}}})", doc).is_ok());
    CHECK(take_claude_hook_callback(doc, call) && call.tool_name == "CronCreate" && call.durable && call.paths.empty());

    CHECK(claude_hook_answer_line("req-7", std::nullopt) ==
          R"({"response":{"request_id":"req-7","response":{},"subtype":"success"},"type":"control_response"})");
    CHECK(claude_hook_answer_line("req-7", std::string("no \"key\"")) ==
          R"({"response":{"request_id":"req-7","response":{"hookSpecificOutput":{"hookEventName":"PreToolUse",)"
          R"("permissionDecision":"deny","permissionDecisionReason":"no \"key\""}},"subtype":"success"},)"
          R"("type":"control_response"})");
}

void test_ledger() {
    HookCallLedger l;
    CHECK(!l.running() && !l.receive("a"));  // no launch: nothing asked
    l.begin_launch(1);
    CHECK(l.receive("a") && l.receive("b"));
    CHECK(!l.receive("a"));             // asked already
    CHECK(!l.answer(2, "a"));           // not this launch's
    CHECK(l.answer(1, "a"));
    CHECK(!l.answer(1, "a"));           // once
    CHECK(!l.receive("a"));             // answered already
    CHECK(!l.answer(1, "zzz"));         // never asked
    l.begin_launch(2);                  // the next driver
    CHECK(l.pending().empty() && l.answered().empty());
    CHECK(!l.answer(1, "b"));           // the old launch's call is never answered to the new one
    CHECK(l.receive("b"));              // the same id from the new driver is a new call
    CHECK(!l.answer(1, "b") && l.answer(2, "b"));
    CHECK(l.receive("c"));
    l.end_launch();
    CHECK(!l.running() && l.pending().empty() && !l.answer(2, "c") && !l.receive("d"));
}

void test_adapter() {
    HarnessAdapter a(Harness::Claude);
    CHECK(a.encode_initialize(1).find("hooks") == std::string::npos);
    a.set_guard_hooks(GuardHooks::All);
    const std::string init = a.encode_initialize(2);
    CHECK(init.find(R"("hooks":{"PreToolUse":[{"hookCallbackIds":["nexus_admin_guards"],"onFailure":"block","timeout":30}]})") !=
          std::string::npos);
    CHECK(!a.claude_init_version().has_value());
    std::vector<proto::DriverMessage> evs;
    CHECK(a.feed_vendor_line(hook_line("req-1", "pkill -f x"), 1, evs, 0).is_ok());
    CHECK(evs.empty());
    auto calls = a.take_hook_calls();
    CHECK(calls.size() == 1 && calls[0].request_id == "req-1" && calls[0].command == std::optional<std::string>("pkill -f x"));
    CHECK(a.take_hook_calls().empty());
    // Taken whatever was registered: a call naming nexus's callback is nexus's to answer.
    HarnessAdapter b(Harness::Claude);
    CHECK(b.feed_vendor_line(hook_line("req-2", "ls"), 1, evs, 0).is_ok());
    CHECK(b.take_hook_calls().size() == 1);
    // Claude's init says its version: "" when it does not.
    CHECK(a.feed_vendor_line(R"({"type":"system","subtype":"init","session_id":"v1","claude_code_version":"2.1.400"})", 1, evs, 0).is_ok());
    CHECK(a.claude_init_version() == std::optional<std::string>("2.1.400"));
    CHECK(b.feed_vendor_line(R"({"type":"system","subtype":"init","session_id":"v2"})", 1, evs, 0).is_ok());
    CHECK(b.claude_init_version() == std::optional<std::string>(""));
    // Codex has no such line.
    HarnessAdapter c(Harness::Codex);
    CHECK(c.encode_initialize(1).find("hooks") == std::string::npos);
}

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions& lo, std::vector<std::string>& argv,
                         std::vector<int>&) {
    if (lo.harness == Harness::Claude) argv.insert(argv.begin(), {"/usr/bin/env", "--"});
    return Status::ok();
}

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::vector<std::string> written;
    std::vector<GuardCall> judged;

    explicit Rig(bool judge) {
        CHECK(st::Store::open(mem, "hook-calls", st::OpenOptions{}, store).is_ok());
        host.set_reply_handler([this](std::string_view line) {
            written.emplace_back(line);
            return std::vector<std::string>{};
        });
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr, {}, 0).is_ok());
        mgr->set_wall_wrapper(pass_through_wall);
        mgr->set_admin_authority([](const std::string& ai) { return ai == "admin"; });
        if (judge) mgr->set_guard_judge([this](GuardCall g) { judged.push_back(std::move(g)); });
    }

    void open(const std::string& id, const std::string& ai, Harness h = Harness::Claude) {
        SessionConfig cfg;
        cfg.session_id = id;
        cfg.ai_name = ai;
        cfg.harness = h;
        cfg.binary = h == Harness::Claude ? "/opt/vendor/bin/claude" : "/opt/vendor/bin/codex";
        cfg.project_dir = "/w/" + ai;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
        CHECK(mgr->start_driver(id).is_ok());
    }

    bool registered() const {
        for (const auto& w : written) {
            if (w.find("\"subtype\":\"initialize\"") != std::string::npos) return w.find("nexus_admin_guards") != std::string::npos;
        }
        return false;
    }
};

/**
 * #2291's agent requests and the guards' hook calls, both handlers present in feed_vendor_line: every Claude
 * hook_callback, nexus's callback or another, is the guards' (take_claude_hook_callback runs first and takes it),
 * and #2291's handler answers none of them; a can_use_tool is #2291's, never a hook call.
 */
void test_hook_callback_beside_agent_requests() {
    HarnessAdapter a(Harness::Claude);
    a.set_guard_hooks(GuardHooks::All);
    a.set_claude_permission_bypass(true);  // #2291's handler answers Claude's control requests for this launch
    a.set_served_tools({"nexus_project"});
    std::vector<proto::DriverMessage> evs;
    for (const std::string& callback : {std::string(kGuardHookCallbackId), std::string("hook_0")}) {
        const std::string line = hook_line("req-" + callback, "ssh root@h", callback);
        CHECK(a.feed_vendor_line(line, 1, evs, 0).is_ok());
        CHECK(evs.empty());
        CHECK(!a.has_agent_replies());  // #2291's handler wrote no answer and logged nothing
        const auto calls = a.take_hook_calls();
        CHECK(calls.size() == 1 && calls[0].request_id == "req-" + callback &&
              calls[0].foreign == (callback != kGuardHookCallbackId));
        // #2291's own reader of Claude's control requests leaves a hook_callback to the guards, whoever is first.
        JsonValue doc;
        CHECK(parse_json(line, doc, proto::kMaxVendorLineBytes).is_ok());
        agent_requests::Context ctx;
        ctx.harness = Harness::Claude;
        ctx.claude_bypass = true;
        agent_requests::Answer ans;
        CHECK(!agent_requests::answer_claude_control_request(doc, ctx, ans));
        CHECK(ans.replies.empty() && ans.log.empty());
    }
    // A can_use_tool is #2291's to answer: no hook call.
    CHECK(a.feed_vendor_line(R"({"type":"control_request","request_id":"perm-1","request":{"subtype":"can_use_tool",)"
                             R"("tool_name":"Bash","input":{"command":"ls"}}})",
                             1, evs, 0).is_ok());
    CHECK(a.take_hook_calls().empty());
    CHECK(a.has_agent_replies());
}

void test_session_admin() {
    Rig r(true);
    r.open("adm", "admin");
    CHECK(r.registered());
    const std::int64_t pid = r.mgr->driver_pid("adm");

    std::uint64_t now = 1000;
    r.host.enqueue_stdout_all(hook_line("req-1", "ssh root@h"));
    r.host.enqueue_stdout_all(hook_line("req-1", "ssh root@h"));  // asked again: judged once
    CHECK(r.mgr->poll_session("adm", 0, ++now).is_ok());
    CHECK(r.judged.size() == 1);
    if (r.judged.size() != 1) return;
    const GuardCall g = r.judged[0];
    CHECK(g.session_id == "adm" && g.ai_name == "admin" && g.launch == 1 && g.harness_pid == pid);
    CHECK(g.fallback_cwd == "/w/admin" && g.call.request_id == "req-1" && g.call.command == std::optional<std::string>("ssh root@h"));
    CHECK(r.mgr->hook_call_ledger("adm")->pending().count("req-1") == 1);

    r.written.clear();
    CHECK(r.mgr->answer_hook_call("adm", g.launch, "req-1", std::string("refused")).is_ok());
    CHECK(r.written.size() == 1 && r.written[0] == claude_hook_answer_line("req-1", std::string("refused")));
    CHECK(!r.mgr->answer_hook_call("adm", g.launch, "req-1", std::nullopt).is_ok());  // once
    CHECK(r.written.size() == 1);

    // The driver dies with a call unanswered; the next driver is another launch.
    r.host.enqueue_stdout_all(hook_line("req-2", "ls"));
    CHECK(r.mgr->poll_session("adm", 0, ++now).is_ok());
    CHECK(r.judged.size() == 2);
    CHECK(r.mgr->handle_driver_crash("adm", "killed").is_ok());
    CHECK(!r.mgr->hook_call_ledger("adm")->running());
    r.written.clear();
    CHECK(!r.mgr->answer_hook_call("adm", 1, "req-2", std::nullopt).is_ok());
    CHECK(r.mgr->start_driver("adm").is_ok());
    CHECK(r.registered());
    CHECK(r.mgr->hook_call_ledger("adm")->launch() == 2);
    const std::size_t before = r.written.size();
    CHECK(!r.mgr->answer_hook_call("adm", 1, "req-2", std::nullopt).is_ok());  // never to the new driver
    CHECK(r.written.size() == before);
    r.host.enqueue_stdout_all(hook_line("req-2", "ls"));  // the new driver's own req-2
    CHECK(r.mgr->poll_session("adm", 0, ++now).is_ok());
    CHECK(r.judged.size() == 3 && r.judged.back().launch == 2);
    CHECK(r.mgr->answer_hook_call("adm", 2, "req-2", std::nullopt).is_ok());
    CHECK(r.written.size() == before + 1 && r.written.back() == claude_hook_answer_line("req-2", std::nullopt));

    // A hook_callback naming another callback: never judged, refused at once (fail closed), once.
    r.written.clear();
    r.host.enqueue_stdout_all(hook_line("req-3", "ls", "hook_0"));
    r.host.enqueue_stdout_all(hook_line("req-3", "ls", "hook_0"));
    CHECK(r.mgr->poll_session("adm", 0, ++now).is_ok());
    CHECK(r.judged.size() == 3);
    CHECK(r.written.size() == 1 && r.written[0] == claude_hook_answer_line("req-3", std::string(kForeignHookReason)));
}

void test_session_walled_and_unguarded() {
    // A walled Claude's wall holds it, and its calls are the seat's to forge: it is asked of the two tools whose work would
    // outlive the person's stop, and of no other. One of another tool that names nexus's callback anyway is refused each
    // time, never judged, and nothing of it is kept.
    Rig r(true);
    r.mgr->set_wall_env_wrapper([](const SessionConfig& c, const HarnessLaunchOptions& lo, std::vector<std::string>& argv,
                                   std::vector<int>& fds, std::map<std::string, std::string>&) {
        return pass_through_wall(c, lo, argv, fds);
    });
    r.open("w", "walled");
    CHECK(r.registered());
    CHECK(std::any_of(r.written.begin(), r.written.end(), [](const auto& w) { return w.find(R"("matcher":"CronCreate|RemoteTrigger")") != std::string::npos; }));
    r.written.clear();
    r.host.enqueue_stdout_all(hook_line("req-1", "pkill -f x"));
    r.host.enqueue_stdout_all(hook_line("req-1", "pkill -f x", "hook_0"));
    CHECK(r.mgr->poll_session("w", 0, 1).is_ok());
    CHECK(r.judged.empty());
    CHECK(r.written.size() == 2 && r.written[0] == claude_hook_answer_line("req-1", std::string("unjudged")));
    r.host.enqueue_stdout_all(R"({"type":"control_request","request_id":"req-2","request":{"subtype":"hook_callback","callback_id":"nexus_admin_guards","input":{"tool_name":"RemoteTrigger","tool_input":{}}}})");
    CHECK(r.mgr->poll_session("w", 0, 2).is_ok());
    CHECK(r.judged.size() == 1 && r.judged[0].later_work_only && r.judged[0].call.tool_name == "RemoteTrigger");
    // One too old to hold the hook closed is no reason to stop a seat its wall holds.
    r.host.enqueue_stdout_all(R"({"type":"system","subtype":"init","session_id":"vs-1","claude_code_version":"2.1.1"})");
    CHECK(r.mgr->poll_session("w", 0, 3).is_ok());
    CHECK(r.mgr->session("w")->last_error_code != "guard_claude_version");

    // The admin's harness pid is the spawned process's own, so its shells are below it; an id no Claude gives is not
    // kept.
    Rig a(true);
    a.open("adm", "admin");
    a.host.enqueue_stdout_all(hook_line(std::string(kMaxHookRequestIdBytes + 1, 'i'), "pkill -f x"));
    CHECK(a.mgr->poll_session("adm", 0, 1).is_ok());
    CHECK(a.judged.empty());
    a.host.enqueue_stdout_all(hook_line("req-1", "pkill -f x"));
    CHECK(a.mgr->poll_session("adm", 0, 2).is_ok());
    CHECK(a.judged.size() == 1 && a.judged[0].harness_pid == a.mgr->driver_pid("adm") && a.judged[0].harness_pid > 0);

    Rig none(false);
    none.open("adm", "admin");
    CHECK(!none.registered());  // no judge: no hook
    // A call naming nexus's callback anyway is refused, never let through.
    none.written.clear();
    none.host.enqueue_stdout_all(hook_line("req-1", "ssh root@h"));
    CHECK(none.mgr->poll_session("adm", 0, 1).is_ok());
    CHECK(none.written.size() == 1 && none.written[0] == claude_hook_answer_line("req-1", std::string("unjudged")));
}

std::string init_line(const std::string& version) {
    return version == "-" ? std::string(R"({"type":"system","subtype":"init","session_id":"vs-1"})")
                          : R"({"type":"system","subtype":"init","session_id":"vs-1","claude_code_version":")" + version +
                                R"("})";
}

void test_version_gate() {
    // A Claude that holds the hook closed: judged as ever.
    {
        Rig r(true);
        r.open("adm", "admin");
        r.host.enqueue_stdout_all(init_line("2.1.322"));
        r.host.enqueue_stdout_all(hook_line("req-1", "ls"));
        CHECK(r.mgr->poll_session("adm", 0, 1).is_ok());
        CHECK(r.judged.size() == 1);
        CHECK(r.mgr->session("adm")->last_error_code != "guard_claude_version");
    }
    // Older, or saying nothing: stopped before it runs a tool, and what it asks meanwhile refused.
    for (const char* v : {"2.1.300", "-"}) {
        Rig r(true);
        r.open("adm", "admin");
        r.host.enqueue_stdout_all(init_line(v));
        r.host.enqueue_stdout_all(hook_line("req-1", "ls"));
        r.written.clear();
        CHECK(r.mgr->poll_session("adm", 0, 1).is_ok());
        CHECK(r.judged.empty());
        CHECK(r.mgr->session("adm")->last_error_code == "guard_claude_version");
        // The driver is being stopped: its call is refused if the answer still reaches it, never let through.
        for (const auto& w : r.written) {
            CHECK(w != claude_hook_answer_line("req-1", std::nullopt));
            CHECK(w.find("req-1") == std::string::npos ||
                  w == claude_hook_answer_line("req-1", std::string("guard_claude_version")));
        }
    }
    // An unguarded seat (no judge) is not gated.
    {
        Rig r(false);
        r.open("adm", "admin");
        r.host.enqueue_stdout_all(init_line("2.1.1"));
        CHECK(r.mgr->poll_session("adm", 0, 1).is_ok());
        CHECK(r.mgr->session("adm")->last_error_code != "guard_claude_version");
    }
}

/**
 * The session's runtime replaced whole (clear_session_context) keeps no launch number of its own: the next driver is
 * a later launch, so a judgement of the old driver's call is never written to the new driver's call of the same id.
 * (The number was the runtime's, and started again: the old launch 1 and the new launch 1, the old answer written.)
 */
void test_clear_context_numbers_on() {
    Rig r(true);
    r.open("adm", "admin");
    r.host.enqueue_stdout_all(hook_line("req-1", "ls"));
    CHECK(r.mgr->poll_session("adm", 0, 1).is_ok());
    CHECK(r.judged.size() == 1);
    if (r.judged.size() != 1) return;
    const std::uint64_t old_launch = r.judged[0].launch;
    CHECK(r.mgr->clear_session_context("adm").is_ok());
    CHECK(r.mgr->start_driver("adm").is_ok());
    const auto* ledger = r.mgr->hook_call_ledger("adm");
    CHECK(ledger != nullptr && ledger->running() && ledger->launch() > old_launch);
    r.host.enqueue_stdout_all(hook_line("req-1", "ssh root@h"));
    CHECK(r.mgr->poll_session("adm", 0, 2).is_ok());
    CHECK(r.judged.size() == 2 && r.judged.back().launch != old_launch);
    r.written.clear();
    CHECK(!r.mgr->answer_hook_call("adm", old_launch, "req-1", std::nullopt).is_ok());  // the old judgement: dropped
    CHECK(r.written.empty());
    if (r.judged.size() == 2) {
        CHECK(r.mgr->answer_hook_call("adm", r.judged.back().launch, "req-1", std::string("refused")).is_ok());
        CHECK(r.written.size() == 1 && r.written[0] == claude_hook_answer_line("req-1", std::string("refused")));
    }
}

/**
 * A held driver is adopted only under the launch decision it was started with, the guards' hook included: one
 * started without the hook is stopped when the manager now guards the seat, never adopted as if it asked nexus.
 */
// A server taking over held drivers: the new manager has its judge before it compares launches, so a guarded admin
// Claude is adopted, still guarded, with its pid.
void test_a_guarded_driver_is_adopted_at_a_swap() {
    Rig r(true);
    r.open("adm", "admin");
    std::map<std::string, HandoverProcessState> held;
    CHECK(r.mgr->detach_session_for_handover("adm", held["adm"]).is_ok());
    const auto pid = held["adm"].pid;
    const auto admin = [](const std::string& ai) { return ai == "admin"; };
    std::unique_ptr<DriverSessionManager> next;
    CHECK(DriverSessionManager::open_for_swap(*r.store, r.host, "srv1", "/srv", held, next, {}, 0, admin,
                                              [&r](GuardCall g) { r.judged.push_back(std::move(g)); }).is_ok());
    CHECK(next != nullptr && next->driver_pid("adm") == pid && pid > 0);
}

void test_held_driver_without_the_hook_is_stopped() {
    for (const bool started_guarded : {false, true}) {
        Rig r(started_guarded);
        r.open("adm", "admin");
        CHECK(r.registered() == started_guarded);
        HandoverProcessState held;
        CHECK(r.mgr->detach_session_for_handover("adm", held).is_ok());
        if (!started_guarded) r.mgr->set_guard_judge([&r](GuardCall g) { r.judged.push_back(std::move(g)); });
        const Status st = r.mgr->reattach_held_driver("adm", held, 10);
        if (started_guarded) {
            CHECK(st.is_ok());  // the same decision: adopted
            CHECK(r.mgr->driver_pid("adm") == held.pid);
        } else {
            CHECK(st.code() == Status::Code::Refused);  // started without the hook: stopped, not adopted
            CHECK(r.mgr->driver_pid("adm") <= 0);
        }
    }
}

}  // namespace

int main() {
    test_wire();
    test_ledger();
    test_adapter();
    test_hook_callback_beside_agent_requests();
    test_session_admin();
    test_session_walled_and_unguarded();
    test_version_gate();
    test_clear_context_numbers_on();
    test_held_driver_without_the_hook_is_stopped();
    test_a_guarded_driver_is_adopted_at_a_swap();
    std::printf("app_drivers_hook_calls_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 && g_checks > 0 ? 0 : 1;
}
