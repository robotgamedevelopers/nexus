// /restart of one AI on the server (app/drivers/restart.cpp; v1 #2018): the stop path, then a fresh driver on the same
// vendor session; never refused; a sign-in hold stands; only that AI. Mock processes only: no real time, sockets or
// network.
#include "sessions.h"

#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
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

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                         std::vector<int>&) {
    return Status::ok();
}

// Every line written to any mock driver, with the number of drivers spawned when it was written, so a test can tell
// what reached the old driver (before the restart's spawn) from what reached the new one.
struct Written {
    std::size_t spawned_then = 0;
    std::string line;
};

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<Written> written;
    MockProcessHost host;
    std::unique_ptr<DriverSessionManager> mgr;

    explicit Rig(bool with_wall = true) {
        host.set_reply_handler([this](std::string_view line) {
            written.push_back(Written{host.spawned_specs().size(), std::string(line)});
            return std::vector<std::string>{};
        });
        CHECK(st::Store::open(mem, "restart", st::OpenOptions{}, store).is_ok());
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        if (with_wall) mgr->set_wall_wrapper(pass_through_wall);
    }

    void add(const char* id, const char* ai, Harness h = Harness::Mock) {
        SessionConfig cfg;
        cfg.session_id = id;
        cfg.ai_name = ai;
        cfg.harness = h;
        cfg.binary = "/bin/driver";
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }

    bool stop_written_while(std::size_t spawned) const {
        for (const auto& w : written) {
            if (w.spawned_then == spawned && w.line.find("\"stop\"") != std::string::npos) return true;
        }
        return false;
    }
    std::size_t stops_written() const {
        std::size_t n = 0;
        for (const auto& w : written) n += (w.line.find("\"stop\"") != std::string::npos) ? 1 : 0;
        return n;
    }
};

// The person's /restart in ada's tab, mid-turn: the stop reaches ada's old driver, the old driver ends, a fresh one
// starts with no turn open and no RETURNED owed; bo, mid-turn too, keeps its driver, its turn and its queue.
void test_restart_stops_then_starts_only_its_ai() {
    Rig r;
    r.add("ada", "ada");
    r.add("bo", "bo");
    CHECK(r.mgr->start_driver("ada").is_ok());
    CHECK(r.mgr->start_driver("bo").is_ok());
    CHECK(r.host.spawned_specs().size() == 2);
    CHECK(r.mgr->submit_prompt("ada", "ada's turn").is_ok());
    CHECK(r.mgr->submit_prompt("bo", "bo's turn").is_ok());
    CHECK(r.mgr->submit_prompt("bo", "bo's queued").is_ok());
    CHECK(r.mgr->session("ada")->open_turn != 0);
    CHECK(r.mgr->session("bo")->open_turn != 0);
    const std::int64_t ada_old = r.mgr->driver_pid("ada");
    const std::int64_t bo_old = r.mgr->driver_pid("bo");
    const std::uint64_t bo_turn = r.mgr->session("bo")->open_turn;
    const std::uint32_t ada_owed = r.mgr->session("ada")->return_owed;

    std::string notice;
    CHECK(r.mgr->submit_user_command("ada", "/restart", &notice).is_ok());

    // The stop path ran on ada's old driver, before the fresh one was spawned; bo was sent no stop.
    CHECK(r.stop_written_while(2));
    CHECK(r.stops_written() == 1);
    // A fresh driver for ada, ready: alive, not down, no turn open, nothing owed for a cut the person asked for.
    CHECK(r.host.spawned_specs().size() == 3);
    const SessionSnapshot* ada = r.mgr->session("ada");
    CHECK(ada->driver_alive);
    CHECK(!ada->driver_down);
    CHECK(ada->open_turn == 0);
    CHECK(ada->return_owed == ada_owed);
    CHECK(r.mgr->driver_pid("ada") != ada_old);
    CHECK(r.mgr->driver_pid("ada") > 0);
    CHECK(notice.find("Restarted") != std::string::npos);
    // bo is untouched.
    const SessionSnapshot* bo = r.mgr->session("bo");
    CHECK(r.mgr->driver_pid("bo") == bo_old);
    CHECK(bo->driver_alive);
    CHECK(bo->open_turn == bo_turn);
    CHECK(bo->queue.size() == 1);
    std::printf("  PASS test_restart_stops_then_starts_only_its_ai\n");
}

// Never refused: a restart with no driver ever started, and one with the driver down after a crash, both start one.
void test_restart_is_never_refused() {
    Rig r;
    r.add("cold", "cold");
    CHECK(r.mgr->restart_driver("cold", 1000).is_ok());
    CHECK(r.host.spawned_specs().size() == 1);
    CHECK(r.mgr->session("cold")->driver_alive);

    CHECK(r.mgr->submit_prompt("cold", "a turn the crash cuts").is_ok());
    CHECK(r.mgr->handle_driver_crash("cold", "killed").is_ok());
    CHECK(r.mgr->session("cold")->driver_down);
    CHECK(!r.mgr->session("cold")->driver_alive);
    CHECK(r.mgr->restart_driver("cold", 2000).is_ok());
    CHECK(r.host.spawned_specs().size() == 2);
    CHECK(r.mgr->session("cold")->driver_alive);
    CHECK(!r.mgr->session("cold")->driver_down);

    // Twice in a row is two restarts, not one refused.
    CHECK(r.mgr->restart_driver("cold", 3000).is_ok());
    CHECK(r.host.spawned_specs().size() == 3);
    CHECK(r.mgr->session("cold")->driver_alive);
    std::printf("  PASS test_restart_is_never_refused\n");
}

// The context is the one thing kept: the fresh driver resumes the same vendor session.
void test_restart_keeps_the_conversation() {
    Rig r;
    r.add("cl", "cl", Harness::Claude);
    CHECK(r.mgr->start_driver("cl").is_ok());
    r.host.enqueue_stdout_all(R"({"type":"system","subtype":"init","session_id":"vend-1"})");
    CHECK(r.mgr->poll_session("cl", 0, 1000).is_ok());
    CHECK(r.mgr->session("cl")->vendor_session_id == "vend-1");

    CHECK(r.mgr->restart_driver("cl", 2000).is_ok());
    CHECK(r.host.spawned_specs().size() == 2);
    CHECK(r.mgr->session("cl")->vendor_session_id == "vend-1");
    const auto& argv = r.host.spawned_specs()[1].argv;
    bool resumes = false;
    for (std::size_t i = 0; i + 1 < argv.size(); ++i) {
        if (argv[i] == "--resume" && argv[i + 1] == "vend-1") resumes = true;
    }
    CHECK(resumes);
    std::printf("  PASS test_restart_keeps_the_conversation\n");
}

// A sign-in hold stands: the stop runs, no driver starts, the session waits for the sign-in; it is not a refusal.
void test_restart_keeps_a_sign_in_hold() {
    Rig r;
    r.add("si", "si");
    CHECK(r.mgr->start_driver("si").is_ok());
    CHECK(r.mgr->submit_prompt("si", "a turn").is_ok());
    proto::Error nc;
    nc.cause = "Not signed in";
    nc.turn = r.mgr->session("si")->open_turn;
    nc.code = proto::ErrorCode::NoCredential;
    r.host.enqueue_stdout_all(proto::encode_driver_message(nc));
    CHECK(r.mgr->poll_session("si", 0, 1000).is_ok());
    CHECK(r.mgr->session("si")->sign_in_held);

    std::string notice;
    CHECK(r.mgr->submit_user_command("si", "/restart", &notice).is_ok());
    CHECK(r.host.spawned_specs().size() == 1);
    CHECK(!r.mgr->session("si")->driver_alive);
    CHECK(r.mgr->session("si")->driver_down);
    CHECK(r.mgr->session("si")->sign_in_held);
    CHECK(r.mgr->session("si")->open_turn == 0);
    CHECK(notice.find("sign-in") != std::string::npos);
    std::printf("  PASS test_restart_keeps_a_sign_in_hold\n");
}

// A start that fails is reported as that start's failure, after the stop: here a non-admin Claude driver with no
// wall set, which start_driver refuses before anything is spawned.
void test_restart_reports_a_failed_start() {
    Rig r(/*with_wall=*/false);
    r.add("nw", "nw", Harness::Claude);
    std::string notice;
    const Status s = r.mgr->submit_user_command("nw", "/restart", &notice);
    CHECK(!s.is_ok());
    CHECK(s.code() == Status::Code::Refused);
    CHECK(r.host.spawned_specs().empty());
    CHECK(notice.find("failed to start") != std::string::npos);
    std::printf("  PASS test_restart_reports_a_failed_start\n");
}

// Only the exact command restarts the AI; /restart window (the window's own) and other words after it restart nothing.
void test_restart_with_words_after_restarts_nothing() {
    Rig r;
    r.add("w", "w");
    CHECK(r.mgr->start_driver("w").is_ok());
    const std::int64_t pid = r.mgr->driver_pid("w");
    std::string notice;
    CHECK(r.mgr->submit_user_command("w", "/restart window", &notice).is_ok());
    CHECK(r.host.spawned_specs().size() == 1);
    CHECK(r.mgr->driver_pid("w") == pid);
    CHECK(notice.find("takes nothing after it") != std::string::npos);
    std::printf("  PASS test_restart_with_words_after_restarts_nothing\n");
}

} // namespace

int main() {
    test_restart_stops_then_starts_only_its_ai();
    test_restart_is_never_refused();
    test_restart_keeps_the_conversation();
    test_restart_keeps_a_sign_in_hold();
    test_restart_reports_a_failed_start();
    test_restart_with_words_after_restarts_nothing();
    std::printf("app_drivers_restart: %d checks passed\n", g_checks);
    return 0;
}
