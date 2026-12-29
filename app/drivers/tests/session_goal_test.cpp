// A session's goal is the one its harness says it holds (session_goal.cpp): the lines of Claude 2.1.322, Codex 0.167.2
// and Grok 1.0.92, as v1.0.80's drivers read them (drivers/claude/src/driver.ts goalSaid; drivers/rpc/nexus_rpc/
// codex_goal.py; backends.py grok_goal, with the recordings under drivers/rpc/fixtures).
#include "adapters.h"
#include "sessions.h"
#include "store.h"

#include <cstdio>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

static int g_checks = 0;
static int g_failed = 0;
#define CHECK(c)                                                                 \
    do {                                                                         \
        ++g_checks;                                                              \
        if (!(c)) {                                                              \
            ++g_failed;                                                          \
            std::fprintf(stderr, "%s:%d: FAILED: %s\n", __FILE__, __LINE__, #c); \
        }                                                                        \
    } while (0)

namespace {

// What the line says of the goal: "set:<text>", "cleared", or "" for nothing. Nothing else may come of it.
std::string said(HarnessAdapter& a, std::string_view line) {
    std::vector<proto::DriverMessage> out;
    CHECK(a.feed_vendor_line(line, 1, out, 1).is_ok());
    std::string text;
    for (const auto& m : out) {
        const auto* g = std::get_if<proto::Goal>(&m);
        CHECK(g != nullptr);
        if (g) text += g->state == "set" ? "set:" + g->text : g->state;
    }
    return text;
}

void test_claude() {
    HarnessAdapter a(Harness::Claude);
    const auto output = [](const std::string& content) {
        return R"({"type":"system","subtype":"local_command_output","content":")" + content + "\"}";
    };
    CHECK(said(a, output("Goal set: every test passes")) == "set:every test passes");
    CHECK(said(a, output("Goal cleared: every test passes")) == "cleared");
    CHECK(said(a, output("No goal set")) == "cleared");
    CHECK(said(a, output("Compacted")) == "said");      // no word of a goal, unless one was asked for
    CHECK(said(a, R"({"type":"active_goal","value":null})") == "cleared");
    CHECK(said(a, R"({"type":"active_goal","value":{"condition":"every test passes"}})").empty());
}

void test_codex() {
    HarnessAdapter a(Harness::Codex);
    a.bind_codex_thread("parent");
    const auto goal = [](const std::string& thread, const std::string& objective, const std::string& status) {
        return "{\"threadId\":\"" + thread + "\",\"objective\":\"" + objective + "\",\"status\":\"" + status +
               "\",\"tokenBudget\":null,\"tokensUsed\":0}";
    };
    const auto updated = [](const std::string& g, const std::string& thread = "parent") {
        return "{\"method\":\"thread/goal/updated\",\"params\":{\"threadId\":\"" + thread + "\",\"turnId\":null,\"goal\":" + g + "}}";
    };
    CHECK(a.encode_goal_query() ==
          R"({"id":"goal-get-0","jsonrpc":"2.0","method":"thread/goal/get","params":{"threadId":"parent"}})");
    CHECK(said(a, "{\"id\":\"goal-get-0\",\"result\":{\"goal\":" + goal("parent", "Local wire fixture", "active") + "}}") ==
          "set:Local wire fixture");
    CHECK(said(a, updated(goal("parent", "Local wire fixture", "active"))).empty());  // told already
    CHECK(said(a, updated(goal("parent", "second objective", "active"))) == "set:second objective");
    for (const char* status : {"paused", "blocked", "usageLimited", "budgetLimited", "complete"}) {
        CHECK(said(a, updated(goal("parent", "second objective", status))) == "cleared");
        CHECK(said(a, updated(goal("parent", "second objective", "active"))) == "set:second objective");
    }
    CHECK(said(a, updated(goal("child", "a child's", "active"), "child")).empty());  // a child agent's thread
    // The answer to a question asked before these notifications is old, and is not taken.
    CHECK(said(a, R"({"id":"goal-get-0","result":{"goal":null}})").empty());
    CHECK(a.encode_goal_query().find("goal-get-0\"") == std::string::npos);
    CHECK(said(a, R"({"method":"thread/goal/cleared","params":{"threadId":"parent"}})") == "cleared");
    // A Codex with no goals refuses the question: no error of the turn that runs.
    CHECK(said(a, R"({"id":"goal-get-0","error":{"code":-32601,"message":"unknown method"}})").empty());
    // What is no goal of this thread changes nothing.
    std::vector<proto::DriverMessage> out;
    CHECK(!a.feed_vendor_line(updated(goal("other", "x", "active")), 1, out, 1).is_ok() && out.empty());
    CHECK(!a.feed_vendor_line(updated(goal("parent", "x", "resting")), 1, out, 1).is_ok() && out.empty());
}

void test_grok() {
    const auto updated = [](const std::string& sid, const std::string& objective, const std::string& status) {
        return "{\"jsonrpc\":\"2.0\",\"method\":\"_x.ai/session_notification\",\"params\":{\"sessionId\":\"" + sid +
               "\",\"update\":{\"sessionUpdate\":\"goal_updated\",\"goal_id\":\"g\",\"objective\":\"" + objective +
               "\",\"status\":\"" + status + "\"}}}";
    };
    HarnessAdapter a(Harness::Grok);
    std::vector<proto::DriverMessage> out;
    CHECK(a.feed_vendor_line(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"s1"}})", 0, out, 1).is_ok());
    CHECK(said(a, updated("s1", "reply done", "active")) == "set:reply done");
    CHECK(said(a, updated("s1", "reply done", "user_paused")) == "set:reply done");
    CHECK(said(a, updated("s1", "reply done", "budget_limited")).empty());
    CHECK(said(a, updated("s2", "another's", "active")).empty());
    CHECK(said(a, updated("s1", "", "cleared")) == "cleared");
    CHECK(said(a, updated("s1", "reply done", "complete")) == "cleared");
    // A loaded session, whose answer does not name it: its own goal alone, never a sub-agent's.
    HarnessAdapter loaded(Harness::Grok);
    CHECK(said(loaded, updated("s1", "reply done", "active")).empty());
    loaded.bind_loaded_session("s1");
    CHECK(said(loaded, R"({"jsonrpc":"2.0","id":2,"result":{}})").empty());
    CHECK(said(loaded, updated("s1", "reply done", "active")) == "set:reply done");
    CHECK(said(loaded, updated("child", "a child's", "complete")).empty());
}

// The same through the session manager: after a restart of the server the driver loads the session it had.
void test_grok_loaded_after_a_restart() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "goal", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    const auto open = [&] {
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        mgr->set_admin_authority([](const std::string&) { return true; });
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&,
                                 std::vector<std::string>& argv, std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        if (mgr->session("1") != nullptr) CHECK(mgr->start_driver("1").is_ok());
    };
    const auto hear = [&](const std::string& line) {
        host.enqueue_stdout_all(line);
        CHECK(mgr->poll_session("1", 0, 5).is_ok());
    };
    const auto updated = [](const std::string& sid, const std::string& status) {
        return "{\"jsonrpc\":\"2.0\",\"method\":\"_x.ai/session_notification\",\"params\":{\"sessionId\":\"" + sid +
               "\",\"update\":{\"sessionUpdate\":\"goal_updated\",\"objective\":\"reply done\",\"status\":\"" + status + "\"}}}";
    };
    open();
    SessionConfig cfg;
    cfg.session_id = "1";
    cfg.ai_name = "ada";
    cfg.harness = Harness::Grok;
    cfg.binary = "/bin/grok";
    // Its room is written in the account's home, inside the test's own directory.
    const auto home = std::filesystem::current_path() / "session-goal-test-home";
    std::filesystem::remove_all(home);
    std::filesystem::create_directories(home);
    std::filesystem::permissions(home, std::filesystem::perms::owner_all);
    cfg.account_home = cfg.project_dir = home.string();
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->start_driver("1").is_ok());
    hear(R"({"jsonrpc":"2.0","id":2,"result":{"sessionId":"p"}})");
    hear(updated("p", "active"));
    CHECK(mgr->session("1")->goal == "reply done");
    mgr.reset();
    open();
    hear(R"({"jsonrpc":"2.0","id":2,"result":{}})");  // the load is answered; what came before it is replay (row 2.3)
    hear(updated("child", "complete"));
    CHECK(mgr->session("1")->goal == "reply done");
    hear(updated("p", "complete"));
    CHECK(mgr->session("1")->goal.empty());
    std::filesystem::remove_all(home);
}

// The goal is kept with the session, over the driver's end and a restart of the server, until the harness says it is
// gone or the conversation is cleared.
void test_kept_with_the_session() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "goal", st::OpenOptions{}, store).is_ok());
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    const auto open = [&] {
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        mgr->set_admin_authority([](const std::string&) { return true; });
    };
    open();
    SessionConfig cfg;
    cfg.session_id = "1";
    cfg.ai_name = "ada";
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/driver";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->start_driver("1").is_ok());
    const auto tell = [&](const std::string& state, const std::string& text) {
        const std::string line = proto::encode_driver_message(proto::Goal{state, text});
        proto::DriverMessage back;
        CHECK(proto::decode_driver_message(line, back).is_ok() && std::get_if<proto::Goal>(&back) != nullptr);
        host.enqueue_stdout_all(line);
        CHECK(mgr->poll_session("1", 0, 5).is_ok());
    };
    const auto goal = [&] { return mgr->session("1")->goal; };
    CHECK(goal().empty());
    tell("set", "ship it");
    CHECK(goal() == "ship it");
    tell("refused", "never mind");
    CHECK(goal() == "ship it");
    CHECK(mgr->handle_driver_crash("1", "ended").is_ok());
    CHECK(goal() == "ship it");
    mgr.reset();
    open();
    CHECK(goal() == "ship it");
    CHECK(mgr->start_driver("1").is_ok());
    tell("cleared", "");
    CHECK(goal().empty());
    tell("set", "again");
    CHECK(goal() == "again");
    CHECK(mgr->clear_session_context("1").is_ok());
    CHECK(goal().empty());
}

} // namespace

int main() {
    test_claude();
    test_codex();
    test_grok();
    test_grok_loaded_after_a_restart();
    test_kept_with_the_session();
    std::printf("app_drivers_session_goal_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
