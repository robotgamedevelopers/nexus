// The person's /compact (app/drivers/session_account.cpp compact_session; v1.0.80 src/sync/hub.cpp:2678-2707 and
// src/server/supervisor.cpp resetContext): a fresh harness session at the next turn, told the conversation so far; the
// conversation itself is as it was; refused while anything runs or waits. Mock processes only: no real time, sockets or
// network.
#include "sessions.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

#define CHECK(x)                                                                    \
    do {                                                                            \
        if (!(x)) {                                                                 \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #x);    \
            std::abort();                                                           \
        }                                                                           \
    } while (0)

const char* const kResult = R"({"type":"result","subtype":"success","is_error":false,"result":"r"})";
const char* const kInit = R"({"type":"system","subtype":"init","session_id":"vendor-1"})";
// A limit: the window that is out, said first, and the turn it fails.
const char* const kFailed = R"({"type":"result","subtype":"error_during_execution","is_error":true})";
const char* const kOut = R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"five_hour","resetsAt":1900000000}})";
constexpr std::uint64_t kNow = 1'798'128'000'000;   // 2026-12-24T16:00:00Z

using Compacted = DriverSessionManager::Compacted;

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<std::string> lines;     // the prompts the drivers were given
    std::unique_ptr<MockProcessHost> host;
    std::unique_ptr<DriverSessionManager> mgr;
    std::uint64_t now = 1000;

    Rig() {
        CHECK(st::Store::open(mem, "compact", st::OpenOptions{}, store).is_ok());
        open();
        SessionConfig cfg;
        cfg.session_id = "1";
        cfg.ai_name = "ada";
        cfg.harness = Harness::Claude;
        cfg.account = "work";
        cfg.binary = "/bin/claude";
        cfg.project_dir = "/srv/proj";
        cfg.account_home = "/srv/harness/claude/ada";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    void open() {
        mgr.reset();
        host = std::make_unique<MockProcessHost>();
        host->set_reply_handler([this](std::string_view line) {
            if (line.find("\"role\":\"user\"") != std::string_view::npos) lines.emplace_back(line);
            return std::vector<std::string>{};
        });
        CHECK(DriverSessionManager::open(*store, *host, "srv1", "/srv", mgr).is_ok());
        mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                 std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        mgr->set_admin_authority([](const std::string&) { return true; });
    }
    const SessionSnapshot& snap() const { return *mgr->session("1"); }
    void send(const std::string& text) { CHECK(mgr->submit_prompt("1", text, nullptr, false, ++now).is_ok()); }
    void say(const std::string& line) {
        host->enqueue_stdout_all(line);
        CHECK(mgr->poll_session("1", 0, ++now).is_ok());
    }
    Compacted compact() {
        auto what = Compacted::AtWork;
        CHECK(mgr->compact_session("1", kNow, what).is_ok());
        return what;
    }
    bool resumed() const {
        const auto& argv = host->spawned_specs().back().argv;
        for (const auto& word : argv) {
            if (word.find("vendor-1") != std::string::npos) return true;
        }
        return false;
    }
};

bool has(const std::string& text, std::string_view word) { return text.find(word) != std::string::npos; }

void test_a_fresh_session_told_the_conversation() {
    Rig r;
    r.send("blue");
    r.say(kInit);
    r.say(kResult);
    CHECK(r.snap().vendor_session_id == "vendor-1" && r.snap().open_turn == 0);
    const auto entries = r.snap().transcript.size();
    CHECK(r.compact() == Compacted::Done);
    CHECK(r.snap().transcript.size() == entries);           // nothing is written into it
    CHECK(!r.snap().driver_alive && r.snap().vendor_session_id.empty() && r.snap().open_turn == 0);
    CHECK(r.lines.size() == 1);                             // and the AI is told nothing yet
    CHECK(r.snap().return_owed == 0);                       // no red cursor for it

    r.open();                                               // kept over a restart of the server
    r.send("Continue");
    CHECK(!r.resumed());
    CHECK(r.lines.size() == 2);
    const std::string& told = r.lines.back();
    CHECK(has(told, "[nexus: The person compacted this conversation at 2026-12-24T16:00:00Z.]"));
    CHECK(has(told, "continues in a fresh harness session") && has(told, "The person: blue"));
    CHECK(told.find("The person: blue") < told.find("Continue"));
    CHECK(r.snap().transcript.back().text == "Continue");   // the person's words alone are shown
    r.say(kInit);
    r.say(kResult);
    r.send("more");
    CHECK(!has(r.lines.back(), "fresh harness session"));   // told once
}

void test_twice_and_before_any_turn() {
    Rig r;
    CHECK(r.compact() == Compacted::Done);
    CHECK(!r.snap().summary_owed);                   // nothing was said yet
    r.send("blue");
    r.say(kInit);
    r.say(kResult);
    CHECK(!r.snap().vendor_session_id.empty() && !r.snap().vendor_session_dir.empty());
    CHECK(r.compact() == Compacted::Done);
    CHECK(r.snap().vendor_session_id.empty() && r.snap().vendor_session_dir.empty());    // the conversation, and where it was
    const std::string owed = r.snap().summary_text;
    CHECK(r.compact() == Compacted::Done);
    CHECK(r.snap().summary_text == owed);                   // not a summary of a summary
}

void test_refused_at_work() {
    Rig r;
    r.send("blue");
    CHECK(r.compact() == Compacted::AtWork);
    CHECK(r.snap().open_turn == 1 && r.snap().driver_alive);
    r.send("green");
    CHECK(r.snap().queue.size() == 1);
    CHECK(r.compact() == Compacted::AtWork);
    CHECK(r.snap().queue.size() == 1 && !r.snap().summary_owed);
    auto what = Compacted::Done;
    CHECK(!r.mgr->compact_session("9", kNow, what).is_ok());
}

// While a /restart's fresh driver is still to be seen ready: said so, and the restart goes on.
void test_while_a_restart_starts() {
    Rig r;
    r.send("blue");
    r.say(kResult);
    CHECK(r.mgr->restart_driver("1", ++r.now).is_ok());
    CHECK(r.compact() == Compacted::Starting);
    CHECK(!r.snap().summary_owed);
}

// The write fails: the driver and the conversation are as they were.
void test_a_failed_write_ends_nothing() {
    Rig r;
    r.send("blue");
    r.say(kInit);
    r.say(kResult);
    r.mem.fail_next_write(4);
    auto what = Compacted::Done;
    CHECK(!r.mgr->compact_session("1", kNow, what).is_ok() && what != Compacted::Done);
    CHECK(r.snap().driver_alive && r.snap().vendor_session_id == "vendor-1" && !r.snap().summary_owed);
}

// Out of credits the command is answered all the same, and the hold stays.
void test_out_of_credits() {
    Rig r;
    r.send("blue");
    r.say(kOut);
    r.say(kFailed);
    CHECK(r.snap().credits.out() && r.snap().open_turn == 0 && r.snap().queue.size() == 1);     // what it cut waits
    const bool down = r.snap().driver_down;
    CHECK(r.compact() == Compacted::Done);
    CHECK(r.snap().credits.out() && r.snap().driver_down == down && !r.snap().driver_alive);
}

} // namespace

int main() {
    test_a_fresh_session_told_the_conversation();
    test_twice_and_before_any_turn();
    test_refused_at_work();
    test_while_a_restart_starts();
    test_a_failed_write_ends_nothing();
    test_out_of_credits();
    std::printf("session compact: 6 cases passed\n");
    return 0;
}
