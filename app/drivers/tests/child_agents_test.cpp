// Each child agent's label, model and effort (swap row 2.11, part 2): what each harness's adapter says of a child, and
// the rows the broker's `who` and /agents read (child_rows.h). The Claude cases are v1.0.80's
// (drivers/claude/test/unit/driver.test.ts "each agent carries the model it runs"), the Grok ones v1's worker types
// (drivers/rpc/nexus_rpc/grok_account.py worker_effort), the Antigravity one v1's pro tier (backends.py _tier_model,
// 72e298024), and the rows v1's Hub::setChildren (src/sync/hub.cpp:5435-5455).
// Unit test: no real time, no sockets, no processes but the mock host's.
#include "adapters.h"
#include "child_rows.h"
#include "sessions.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

int g_checks = 0;

[[noreturn]] void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(x)                          \
    do {                                  \
        ++g_checks;                       \
        if (!(x)) fail_at(#x, __LINE__);  \
    } while (0)

using Strings = std::vector<std::string>;

// The last child-agents line among the events, which must hold one.
proto::ChildAgents last_children(const std::vector<proto::DriverMessage>& evs) {
    for (auto it = evs.rbegin(); it != evs.rend(); ++it) {
        if (const auto* ca = std::get_if<proto::ChildAgents>(&*it)) return *ca;
    }
    fail_at("a child-agents line", __LINE__);
}

bool any_children(const std::vector<proto::DriverMessage>& evs) {
    for (const auto& e : evs) {
        if (std::holds_alternative<proto::ChildAgents>(e)) return true;
    }
    return false;
}

void feed(HarnessAdapter& a, const std::string& line, std::vector<proto::DriverMessage>& evs, std::uint64_t turn = 1) {
    evs.clear();
    CHECK(a.feed_vendor_line(line, turn, evs).is_ok());
}

// v1: the Agent call names a model (an alias) and an effort; the agent's own first message names the model it runs,
// which replaces it, once; an agent with neither says "".
void claude_agent_model_then_its_own() {
    HarnessAdapter claude(Harness::Claude);
    std::vector<proto::DriverMessage> evs;
    feed(claude, R"({"type":"system","subtype":"init","session_id":"S"})", evs);
    feed(claude,
         R"({"type":"assistant","parent_tool_use_id":null,"message":{"id":"m1","content":[{"type":"tool_use","id":"tool-m1","name":"Agent","input":{"description":"probe","prompt":"x","model":"sonnet","effort":"medium"}}]}})",
         evs);
    proto::ChildAgents ca = last_children(evs);
    CHECK(ca.count == 1 && ca.labels == Strings{"probe"});
    CHECK(ca.models == Strings{"sonnet"} && ca.efforts == Strings{"medium"});
    feed(claude,
         R"({"type":"system","subtype":"task_started","task_type":"local_agent","task_id":"a1","tool_use_id":"tool-m1","description":"probe"})",
         evs);
    ca = last_children(evs);
    CHECK(ca.count == 1 && ca.labels == Strings{"probe"});
    CHECK(ca.models == Strings{"sonnet"} && ca.efforts == Strings{"medium"});
    const std::string own =
        R"({"type":"assistant","parent_tool_use_id":"tool-m1","message":{"id":"sub1","model":"claude-sonnet-5-5","content":[{"type":"text","text":"working"}]}})";
    feed(claude, own, evs);
    ca = last_children(evs);
    CHECK(ca.models == Strings{"claude-sonnet-5-5"} && ca.efforts == Strings{"medium"});
    // Told once: the same model again says nothing.
    feed(claude, own, evs);
    CHECK(!any_children(evs));
    feed(claude,
         R"({"type":"system","subtype":"task_started","task_type":"local_agent","task_id":"a2","description":"plain"})",
         evs);
    ca = last_children(evs);
    CHECK(ca.count == 2 && ca.labels == (Strings{"probe", "plain"}));
    CHECK(ca.models == (Strings{"claude-sonnet-5-5", ""}) && ca.efforts == (Strings{"medium", ""}));
    CHECK(claude.active_child_runs() == (std::vector<std::pair<std::string, std::string>>{
                                            {"claude-sonnet-5-5", "medium"}, {"", ""}}));
    // A sub-agent's own Agent call is no child of the main AI at its tool_use; its task counts when task_started
    // says so (v1 driver.ts:2144-2165, 2293-2303).
    feed(claude,
         R"({"type":"assistant","parent_tool_use_id":"tool-m1","message":{"id":"sub2","model":"claude-sonnet-5-5","content":[{"type":"tool_use","id":"tool-n1","name":"Agent","input":{"description":"nested","prompt":"y","model":"haiku"}}]}})",
         evs);
    CHECK(!any_children(evs));
    CHECK(claude.active_child_count() == 2);
    feed(claude,
         R"({"type":"system","subtype":"task_started","task_type":"local_agent","task_id":"n1","tool_use_id":"tool-n1","parent_task_id":"a1","description":"nested"})",
         evs);
    ca = last_children(evs);
    CHECK(ca.count == 3 && ca.labels == (Strings{"probe", "plain", "nested"}));
    // Its model is not read from a sub-agent's call (v1 reads only the main thread's calls).
    CHECK(ca.models == (Strings{"claude-sonnet-5-5", "", ""}));
    feed(claude,
         R"({"type":"system","subtype":"task_notification","task_id":"n1","status":"completed","summary":"ok"})", evs);
    // Its end lets go of what tied it to its call.
    feed(claude,
         R"({"type":"system","subtype":"task_notification","task_id":"a1","status":"completed","summary":"ok"})", evs);
    ca = last_children(evs);
    CHECK(ca.count == 1 && ca.labels == Strings{"plain"});
}

// v1: an effort named by a call that is no Agent call is no child's; a shell's label is its call's own description,
// never its command (a command can hold a secret).
void claude_shells_say_no_command() {
    HarnessAdapter claude(Harness::Claude);
    std::vector<proto::DriverMessage> evs;
    feed(claude, R"({"type":"system","subtype":"init","session_id":"S"})", evs);
    feed(claude,
         R"({"type":"assistant","message":{"id":"m2","content":[{"type":"tool_use","id":"tool-b1","name":"Bash","input":{"command":"cat ~/.ssh/config","run_in_background":true,"effort":"high"}}]}})",
         evs);
    proto::ChildAgents ca = last_children(evs);
    CHECK(ca.count == 1 && ca.efforts.empty());
    CHECK(ca.labels.empty() || ca.labels == Strings{""});
    feed(claude,
         R"({"type":"system","subtype":"task_started","task_type":"local_bash","task_id":"b1","tool_use_id":"tool-b1","is_backgrounded":true,"description":"cat ~/.ssh/config"})",
         evs);
    ca = last_children(evs);
    CHECK(ca.count == 1 && (ca.labels.empty() || ca.labels == Strings{""}));
    // A shell whose call named its own description is labelled by it.
    feed(claude,
         R"({"type":"assistant","message":{"id":"m3","content":[{"type":"tool_use","id":"tool-b2","name":"Bash","input":{"command":"make test","description":"run the tests","run_in_background":true}}]}})",
         evs);
    feed(claude,
         R"({"type":"system","subtype":"task_started","task_type":"local_bash","task_id":"b2","tool_use_id":"tool-b2","is_backgrounded":true,"description":"run the tests"})",
         evs);
    ca = last_children(evs);
    CHECK(ca.count == 2 && ca.labels == (Strings{"", "run the tests"}));
    // A foreground shell moved to the background keeps the label its start gave, never its task id.
    feed(claude,
         R"({"type":"assistant","message":{"id":"m4","content":[{"type":"tool_use","id":"tool-b3","name":"Bash","input":{"command":"sleep 60","description":"wait a while"}}]}})",
         evs);
    feed(claude,
         R"({"type":"system","subtype":"task_started","task_type":"local_bash","task_id":"b3","tool_use_id":"tool-b3","is_backgrounded":false,"description":"wait a while"})",
         evs);
    feed(claude, R"({"type":"system","subtype":"task_updated","task_id":"b3","patch":{"is_backgrounded":true}})", evs);
    ca = last_children(evs);
    CHECK(ca.count == 3 && ca.labels.back() == "wait a while");
}

std::string grok_spawn(const std::string& id, const std::string& type) {
    return R"({"method":"_x.ai/session_notification","params":{"sessionId":"root","update":{"sessionUpdate":"subagent_spawned","subagent_id":")" +
           id + R"(","description":"Shard","model":"grok-4.7")" +
           (type.empty() ? std::string() : R"(,"subagent_type":")" + type + "\"") + "}}}";
}

// v1 GrokAgents.runs: the model Grok reported at the spawn and the effort of the worker type it was spawned as.
void grok_worker_type_effort() {
    HarnessAdapter grok(Harness::Grok);
    std::vector<proto::DriverMessage> evs;
    feed(grok, R"({"id":1,"result":{"sessionId":"root"}})", evs, 0);
    feed(grok, grok_spawn("w1", "nexus-worker"), evs);
    feed(grok, grok_spawn("w2", "nexus-worker-high"), evs);
    feed(grok, grok_spawn("w3", "general-purpose"), evs);
    feed(grok, grok_spawn("w4", "nexus-worker-High"), evs);
    feed(grok, grok_spawn("w5", ""), evs);
    const proto::ChildAgents ca = last_children(evs);
    CHECK(ca.count == 5);
    CHECK(ca.models == (Strings{"grok-4.7", "grok-4.7", "grok-4.7", "grok-4.7", "grok-4.7"}));
    CHECK(ca.efforts == (Strings{"medium", "high", "", "", ""}));
}

void agy_spawn(HarnessAdapter& agy, const std::string& call_id, const std::string& cid, const std::string& model,
               std::vector<proto::DriverMessage>& evs) {
    JsonValue::Object raw;
    raw["Role"] = "Reviewer";
    raw["TypeName"] = "nexus-worker";
    if (!model.empty()) raw["Model"] = model;
    JsonValue::Object upd1, p1, req1;
    upd1["sessionUpdate"] = "tool_call";
    upd1["toolCallId"] = call_id;
    upd1["name"] = "invoke_subagent";
    upd1["rawInput"] = JsonValue(raw);
    upd1["status"] = "in_progress";
    p1["sessionId"] = "root";
    p1["update"] = JsonValue(upd1);
    req1["jsonrpc"] = "2.0";
    req1["method"] = "session/update";
    req1["params"] = JsonValue(p1);
    CHECK(agy.feed_vendor_line(JsonValue(req1).dump(), 1, evs).is_ok());
    JsonValue::Object out_obj;
    out_obj["conversationId"] = cid;
    JsonValue::Object upd2, p2, req2;
    upd2["sessionUpdate"] = "tool_call_update";
    upd2["toolCallId"] = call_id;
    upd2["status"] = "completed";
    upd2["rawOutput"] = JsonValue(out_obj).dump();
    p2["sessionId"] = "root";
    p2["update"] = JsonValue(upd2);
    req2["jsonrpc"] = "2.0";
    req2["method"] = "session/update";
    req2["params"] = JsonValue(p2);
    CHECK(agy.feed_vendor_line(JsonValue(req2).dump(), 1, evs).is_ok());
}

// v1 72e298024: an Antigravity pro child is guessed as gemini-helium at xhigh until its transcript names its model.
void antigravity_pro_is_helium() {
    {
        HarnessAdapter agy(Harness::Antigravity);
        AgentParentContext ctx;
        ctx.model = "gemini-4-carbon";
        ctx.effort = "high";
        ctx.offered_models = {"gemini-4-carbon", "gemini-4-hydrogen", "gemini-helium"};
        ctx.model_efforts = {{"gemini-4-carbon", {"low", "medium", "high"}},
                             {"gemini-4-hydrogen", {"low", "medium", "high", "xhigh"}},
                             {"gemini-helium", {"high", "xhigh"}}};
        agy.set_agent_parent_context(std::move(ctx));
        std::vector<proto::DriverMessage> evs;
        CHECK(agy.feed_vendor_line(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"root"}})", 1, evs).is_ok());
        agy_spawn(agy, "c1", "cid-pro", "pro", evs);
        agy_spawn(agy, "c2", "cid-flash", "flash", evs);
        const proto::ChildAgents ca = last_children(evs);
        CHECK(ca.count == 2);
        CHECK(ca.models == (Strings{"gemini-helium", "gemini-4-hydrogen"}));
        CHECK(ca.efforts == (Strings{"xhigh", "high"}));
    }
    {
        // No catalog yet: pro is gemini-helium at xhigh all the same.
        HarnessAdapter agy(Harness::Antigravity);
        std::vector<proto::DriverMessage> evs;
        CHECK(agy.feed_vendor_line(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"root"}})", 1, evs).is_ok());
        agy_spawn(agy, "c1", "cid-pro", "pro", evs);
        const proto::ChildAgents ca = last_children(evs);
        CHECK(ca.models == Strings{"gemini-helium"} && ca.efforts == Strings{"xhigh"});
    }
}

// v1 Hub::setChildren: the count's rows, at most 1024, each by its place in the lists, "" past a list's end.
void rows_as_v1_sets_them() {
    CHECK(child_rows(0, {"a"}, {"m"}, {"e"}).empty());
    const auto rows = child_rows(3, {"probe", "plain"}, {"sonnet"}, {});
    CHECK(rows.size() == 3);
    CHECK((rows[0] == ChildRow{"probe", "sonnet", ""}));
    CHECK((rows[1] == ChildRow{"plain", "", ""}));
    CHECK((rows[2] == ChildRow{"", "", ""}));
    CHECK(child_rows(5000, {}, {}, {}).size() == kMaxChildRows);
    // A list longer than the count says no more rows than the count.
    CHECK(child_rows(1, {"a", "b"}, {"m", "n"}, {"e", "f"}).size() == 1);
}

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                         std::vector<int>&) {
    return Status::ok();
}

// The rows of a live session: a driver's child-agents line, through the session manager, as the engine reads it.
void rows_of_a_live_session() {
    st::MemFs fs;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(fs, "srv", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "guid", "/srv", mgr).is_ok());
    mgr->set_wall_wrapper(pass_through_wall);
    // Linked against the library as shipped: a Mock driver starts only for the admin seat.
    mgr->set_admin_authority([](const std::string&) { return true; });
    SessionConfig cfg;
    cfg.session_id = "3";
    cfg.ai_name = "ada";
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/mock";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    std::uint64_t t1 = 0;
    CHECK(mgr->submit_prompt("3", "work", &t1, false).is_ok());
    proto::ChildAgents ca;
    ca.count = 2;
    ca.labels = {"review the diff", ""};
    ca.models = {"claude-sonnet-5-5", ""};
    ca.efforts = {"medium", ""};
    host.enqueue_stdout_all(proto::encode_driver_message(ca));
    CHECK(mgr->poll_session("3", 0, 1000).is_ok());
    const SessionSnapshot* snap = mgr->session("3");
    CHECK(snap != nullptr);
    const auto rows = child_rows(*snap);
    CHECK(rows.size() == 2);
    CHECK((rows[0] == ChildRow{"review the diff", "claude-sonnet-5-5", "medium"}));
    CHECK((rows[1] == ChildRow{"", "", ""}));
    proto::ChildAgents none;
    host.enqueue_stdout_all(proto::encode_driver_message(none));
    CHECK(mgr->poll_session("3", 0, 2000).is_ok());
    CHECK(child_rows(*mgr->session("3")).empty());
}

} // namespace

int main() {
    claude_agent_model_then_its_own();
    claude_shells_say_no_command();
    grok_worker_type_effort();
    antigravity_pro_is_helium();
    rows_as_v1_sets_them();
    rows_of_a_live_session();
    std::printf("child_agents_test: %d checks passed\n", g_checks);
    return 0;
}
