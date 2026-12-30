// /restart of one AI on the server (app/drivers/restart.cpp): the stop path, then a fresh driver on the same
// vendor session; never refused; a sign-in hold is lifted; only that AI. And another AI's restart of it
// (app/drivers/admin_mend.cpp), whose hold for a sign-in stays.
// Mock processes only: no real time, sockets or network. Linked against nexus_app_drivers as shipped.
#include "sessions.h"
#include "muse_answers.h"
#include "json.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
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

// A stand-in for the engine's wall: it puts the command inside a test wall program, as the real wall does
// (sandbox-exec ... -- <command> or nexus-wall-exec ... -- <command>), so start_driver sees a wrapped command;
// Claude's permission bypass is given only then (row 1.13). The mock host runs nothing.
Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                         std::vector<int>&) {
    argv.insert(argv.begin(), {"/test/wall-exec", "--"});
    return Status::ok();
}

// Every line written to any mock driver, with the number of drivers spawned when it was written, so a test can tell
// what reached the old driver (before the restart's spawn) from what reached the new one.
struct Written {
    std::size_t spawned_then = 0;
    std::string line;
};

// The mock host, with each driver's end recorded: a restart that let go of the old driver without ending it would
// leave a real process running beside the fresh one.
class EndsRecordingHost final : public ProcessHost {
public:
    explicit EndsRecordingHost(MockProcessHost& inner) : inner_(inner) {}
    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& preserve_fds,
                 std::unique_ptr<ProcessHandle>& out) override {
        if (!fail_second_cwd_needle.empty() && spec.cwd.find(fail_second_cwd_needle) != std::string::npos) {
            if (++cwd_spawns >= 2) return Status::failed("wren-b refused");
        }
        std::unique_ptr<ProcessHandle> h;
        Status s = inner_.spawn(spec, preserve_fds, h);
        if (s.is_ok()) {
            if (!running.empty()) ++beside;
            running.insert(h->pid());
            out = std::make_unique<Handle>(std::move(h), *this);
        }
        return s;
    }
    // Fail the second spawn whose cwd contains this needle. The first start is allowed.
    std::string fail_second_cwd_needle;
    int cwd_spawns = 0;
    // A write whose line contains this text fails. The needle is read when the line is written.
    std::string refuse_substring;
    std::set<std::int64_t> ended;
    // A driver that outlives its TERM and ends only by KILL.
    bool ignore_term = false;
    bool delay_force_exit = false;
    bool refuse_force = false;
    // A driver that ends by itself once its input is closed, as a harness does; and how it was signalled.
    bool ends_on_close = true;
    int terms = 0, kills = 0;
    // Spawns made while an earlier driver this host started still ran.
    int beside = 0;
    std::set<std::int64_t> running;

private:
    class Handle final : public ProcessHandle {
    public:
        Handle(std::unique_ptr<ProcessHandle> h, EndsRecordingHost& host) : h_(std::move(h)), host_(host) {}
        Status write_line(std::string_view line) override {
            if (!host_.refuse_substring.empty() && line.find(host_.refuse_substring) != std::string_view::npos)
                return Status::failed("held line refused");
            return h_->write_line(line);
        }
        Status close_stdin() override {
            if (host_.ends_on_close) {
                gone_ = true;
                host_.ended.insert(h_->pid());
                host_.running.erase(h_->pid());
            }
            return h_->close_stdin();
        }
        Status read_lines(int t, std::vector<std::string>& l, bool& eof) override { return h_->read_lines(t, l, eof); }
        ProcessExit poll_exit() override {
            if (std::exchange(delay_exit_, false)) return {};
            return gone_ ? ProcessExit{true, 0, std::nullopt} : h_->poll_exit();
        }
        Status terminate(bool force) override {
            ++(force ? host_.kills : host_.terms);
            if (host_.ignore_term && !force) return Status::ok();
            if (force && host_.refuse_force) return Status::failed("force stop refused");
            if (force) delay_exit_ = host_.delay_force_exit;
            host_.ended.insert(h_->pid());
            host_.running.erase(h_->pid());
            return h_->terminate(force);
        }
        std::int64_t pid() const override { return h_->pid(); }

    private:
        std::unique_ptr<ProcessHandle> h_;
        EndsRecordingHost& host_;
        bool gone_ = false;
        bool delay_exit_ = false;
    };
    MockProcessHost& inner_;
};

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    std::vector<Written> written;
    MockProcessHost host;
    EndsRecordingHost ends{host};
    std::unique_ptr<DriverSessionManager> mgr;

    explicit Rig(bool with_wall = true) {
        host.set_reply_handler([this](std::string_view line) {
            written.push_back(Written{host.spawned_specs().size(), std::string(line)});
            return std::vector<std::string>{};
        });
        CHECK(st::Store::open(mem, "restart", st::OpenOptions{}, store).is_ok());
        CHECK(DriverSessionManager::open(*store, ends, "srv1", "/srv", mgr).is_ok());
        if (with_wall) mgr->set_wall_wrapper(pass_through_wall);
        // Linked against the library as shipped: a Mock driver starts only for the admin seat, so every AI here is
        // admin but "nw", the non-admin whose start the failed-start test needs refused.
        mgr->set_admin_authority([](const std::string& ai) { return ai != "nw"; });
    }

    void add(const char* id, const char* ai, Harness h = Harness::Mock, const char* project = "") {
        SessionConfig cfg;
        cfg.session_id = id;
        cfg.ai_name = ai;
        cfg.harness = h;
        cfg.binary = "/bin/driver";
        if (project && project[0]) cfg.project_dir = project;
        if (h == Harness::Grok || h == Harness::Antigravity) {
            // Its room is written there at each start (rooms.h), inside the test's own directory.
            const auto home = std::filesystem::current_path() / "restart-test-homes" / std::string(harness_name(h));
            std::filesystem::create_directories(home);
            std::filesystem::permissions(home, std::filesystem::perms::owner_all);
            cfg.account_home = home.string();
        }
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }

    // Every live driver writes its first line, and each session is polled: a pending restart sees its fresh drivers.
    // Returns the last notice of the first session, which is where /restart was typed.
    std::string seen(const std::vector<std::string>& ids, std::uint64_t now_ms) {
        proto::Hello hello;
        hello.harness = "mock";
        host.enqueue_stdout_all(proto::encode_driver_message(hello));
        for (const auto& id : ids) CHECK(mgr->poll_session(id, 0, now_ms).is_ok());
        return last_notice(ids.front());
    }
    std::string last_notice(const std::string& id) const {
        std::string text;
        for (const auto& t : mgr->session(id)->transcript) {
            if (t.kind == SessionSnapshot::TranscriptItem::Kind::Notice) text = t.text;
        }
        return text;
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
    CHECK(r.mgr->submit_prompt("ada", "ada's queued").is_ok());
    CHECK(r.mgr->session("ada")->open_turn != 0);
    CHECK(r.mgr->session("bo")->open_turn != 0);
    const std::int64_t ada_old = r.mgr->driver_pid("ada");
    const std::int64_t bo_old = r.mgr->driver_pid("bo");
    const std::uint64_t bo_turn = r.mgr->session("bo")->open_turn;
    const std::uint32_t ada_owed = r.mgr->session("ada")->return_owed;

    std::string notice;
    CHECK(r.mgr->restart_driver("ada", 1000, &notice).is_ok());

    // The stop path ran on ada's old driver (its queue dropped, as /stop drops it); bo was sent no stop.
    // The open turn does not delay the restart: ada's driver and its children end now, and a fresh one is up.
    CHECK(r.stop_written_while(2));
    CHECK(r.stops_written() == 1);
    CHECK(r.mgr->session("ada")->queue.empty());
    CHECK(notice == "Restarting ada's driver: the work that ran is stopped, and a fresh driver is starting. It has not "
                    "been seen alive yet; this tab says when it is ready, or why it failed.");
    CHECK(r.mgr->session("ada")->stopped_by_person);
    CHECK(!r.mgr->session("ada")->await_person);
    notice = r.seen({"ada"}, 1001);
    CHECK(notice == "Restarting ada's driver: the work that ran is stopped and its driver ends with its child agents, "
                    "then it starts again on the drivers file and its launcher's files as they are now, resuming this "
                    "conversation. As /stop does, everything else goes: what was queued, the wakes and timers it set, its declarations. It is ready for your next prompt.");
    bool cut = false;
    for (const auto& t : r.mgr->session("ada")->transcript)
        cut = cut || t.text == "This turn was ended by the restart: its driver was ended with its child agents before the turn's end.";
    CHECK(cut);
    // A fresh driver for ada, ready: alive, not down, no turn open, nothing owed for a cut the person asked for.
    CHECK(r.host.spawned_specs().size() == 3);
    const SessionSnapshot* ada = r.mgr->session("ada");
    CHECK(ada->driver_alive);
    CHECK(!ada->stopped_by_person);
    CHECK(ada->await_person);
    CHECK(!ada->driver_down);
    CHECK(ada->open_turn == 0);
    CHECK(ada->return_owed == ada_owed);
    CHECK(r.mgr->driver_pid("ada") != ada_old);
    CHECK(r.ends.ended.count(ada_old) == 1);
    CHECK(r.ends.ended.count(bo_old) == 0);
    CHECK(r.mgr->driver_pid("ada") > 0);
    // bo is untouched.
    const SessionSnapshot* bo = r.mgr->session("bo");
    CHECK(r.mgr->driver_pid("bo") == bo_old);
    CHECK(bo->driver_alive);
    CHECK(bo->open_turn == bo_turn);
    CHECK(bo->queue.size() == 1);
    std::printf("  PASS test_restart_stops_then_starts_only_its_ai\n");
}

void test_restart_queues_person_prompt_for_replacement() {
    Rig r;
    r.add("ada", "ada");
    CHECK(r.mgr->start_driver("ada").is_ok());
    CHECK(r.mgr->submit_prompt("ada", "outgoing turn").is_ok());
    const auto outgoing = r.mgr->session("ada")->open_turn;
    CHECK(r.mgr->submit_prompt("ada", "held mail", nullptr, true).is_ok());
    std::string answer;
    CHECK(r.mgr->restart_driver("ada", 1000, &answer).is_ok());
    CHECK(answer.find("It is ready for your next prompt.") == std::string::npos);
    CHECK(r.seen({"ada"}, 1001).find("It is ready for your next prompt.") != std::string::npos);
    CHECK(r.mgr->session("ada")->queue.size() == 1);
    CHECK(r.mgr->session("ada")->await_person);
    CHECK(!r.mgr->session("ada")->stopped_by_person);
    std::size_t held = 0;
    for (const auto& write : r.written) {
        if (write.line.find("held mail") == std::string::npos) continue;
        ++held;
    }
    CHECK(held == 0);
    CHECK(r.mgr->submit_prompt("ada", "replacement prompt").is_ok());
    CHECK(r.written.back().line.find("replacement prompt") != std::string::npos);
    CHECK(r.written.back().line.find("held mail") == std::string::npos);
    proto::Error error;
    error.cause = "Not signed in";
    error.code = proto::ErrorCode::NoCredential;
    error.turn = outgoing;
    r.host.enqueue_stdout_all(proto::encode_driver_message(error));
    CHECK(r.mgr->poll_session("ada", 0, 1500).is_ok());
    CHECK(r.host.spawned_specs().size() == 2);
    CHECK(!r.mgr->session("ada")->sign_in_held);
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

// A restart lifts a sign-in hold and starts a driver. An admin AI's keeps the hold.
void sign_in_held(Rig& r, const char* id) {
    r.add(id, id);
    CHECK(r.mgr->start_driver(id).is_ok());
    CHECK(r.mgr->submit_prompt(id, "a turn").is_ok());
    proto::Error nc;
    nc.cause = "Not signed in";
    nc.turn = r.mgr->session(id)->open_turn;
    nc.code = proto::ErrorCode::NoCredential;
    r.host.enqueue_stdout_all(proto::encode_driver_message(nc));
    CHECK(r.mgr->poll_session(id, 0, 1000).is_ok());
    CHECK(r.mgr->session(id)->sign_in_held);
}

void test_person_restart_lifts_a_sign_in_hold() {
    {
        Rig r;
        sign_in_held(r, "si");
        std::string notice;
        CHECK(r.mgr->restart_driver("si", 2000, &notice).is_ok());
        CHECK(r.host.spawned_specs().size() == 2);
        CHECK(r.mgr->session("si")->driver_alive);
        CHECK(!r.mgr->session("si")->sign_in_held);
        CHECK(notice.rfind("Restarting si's driver: a fresh driver is starting.", 0) == 0);
        CHECK(r.seen({"si"}, 2001).rfind("Restarting si's driver: it ", 0) == 0);
    }
    std::printf("  PASS test_person_restart_lifts_a_sign_in_hold\n");
}

// A start that fails is said in the answer (the command itself never fails), after the stop: here a non-admin Claude driver with no
// wall set, which start_driver refuses before anything is spawned.
void test_restart_reports_a_failed_start() {
    Rig r(/*with_wall=*/false);
    r.add("nw", "nw", Harness::Claude);
    std::string notice;
    CHECK(r.mgr->restart_driver("nw", 1000, &notice).is_ok());
    CHECK(r.host.spawned_specs().empty());
    CHECK(notice.rfind("Restarting nw's driver: the start failed: ", 0) == 0);
    std::printf("  PASS test_restart_reports_a_failed_start\n");
}

// A /restart whose start is refused at once for want of a login (no definition is waited for, so start_gate.cpp's
// refuse_start is not asked) holds the session and its account, as any other start does: the sign-in is offered. Both ways
// there: with no old driver to wait for, and at the poll that sees a slow one gone. The login's landing lifts the hold, and
// the person's stop stays.
void test_a_restart_with_no_login_asks_for_one() {
    for (const bool slow : {false, true}) {
        Rig r;
        bool login = true;
        r.mgr->set_claude_token_source([&](const SessionConfig&, int& fd) {
            fd = -1;
            return login ? Status::ok() : Status::refused("no-credential: the account team is not logged in");
        });
        SessionConfig cfg;
        cfg.session_id = cfg.ai_name = "cl";
        cfg.harness = Harness::Claude;
        cfg.binary = "/bin/driver";
        cfg.account = "team";
        CHECK(r.mgr->create_or_update_session(cfg).is_ok());
        CHECK(r.mgr->start_driver("cl").is_ok());
        CHECK(!r.mgr->account_signed_out("team"));
        login = false;
        r.ends.ignore_term = slow;
        std::string notice;
        CHECK(r.mgr->restart_driver("cl", 1000, &notice).is_ok());
        CHECK((notice.find("the start failed: no-credential: ") != std::string::npos) == !slow);
        for (std::uint64_t now = 1001; slow && now < 60'000; now += 1000) CHECK(r.mgr->poll_session("cl", 0, now).is_ok());
        const auto* snap = r.mgr->session("cl");
        CHECK(snap->sign_in_held && r.mgr->account_signed_out("team"));
        CHECK(snap->stopped_by_person && !snap->driver_alive && snap->failed_starts == 0);
        CHECK(snap->last_error_message.find("team is not logged in") != std::string::npos);
        CHECK(r.host.spawned_specs().size() == 1);
        login = true;
        (void)r.mgr->clear_account_sign_in_hold("team", 70'000);
        CHECK(!snap->sign_in_held && !r.mgr->account_signed_out("team") && snap->stopped_by_person);
    }
    std::printf("  PASS test_a_restart_with_no_login_asks_for_one\n");
}

// Only the exact command restarts the AI. Words after it, including "window", restart nothing.
void test_restart_with_words_after_restarts_nothing() {
    Rig r;
    r.add("w", "w");
    CHECK(r.mgr->start_driver("w").is_ok());
    const std::int64_t pid = r.mgr->driver_pid("w");
    std::string notice;
    CHECK(r.mgr->submit_user_command("w", "/restart window", &notice).is_ok());
    CHECK(r.host.spawned_specs().size() == 1);
    CHECK(r.mgr->driver_pid("w") == pid);
    CHECK(notice == "Use /restart on its own to restart this AI's driver.");
    std::printf("  PASS test_restart_with_words_after_restarts_nothing\n");
}

// Every session of the AI restarts, never another AI's; their ended background work is told at the next prompt.
void test_restart_reaches_every_session_of_the_ai() {
    Rig r;
    r.add("a1", "ada");
    r.add("a2", "ada");
    r.add("b1", "bo");
    CHECK(r.mgr->start_driver("a1").is_ok());
    CHECK(r.mgr->start_driver("a2").is_ok());
    CHECK(r.mgr->start_driver("b1").is_ok());
    const std::int64_t bo = r.mgr->driver_pid("b1");
    // A background task outlives the last completed turn. An idle stop still
    // has to be a valid protocol message and reach the outgoing driver.
    std::uint64_t previous_turn = 0;
    for (int i = 0; i < 2; ++i) {
        CHECK(r.mgr->submit_prompt("a1", "work", &previous_turn).is_ok());
        proto::Done finished;
        finished.turn = previous_turn;
        finished.outcome = proto::Outcome::Ok;
        r.host.enqueue_stdout_all(proto::encode_driver_message(finished));
        CHECK(r.mgr->poll_session("a1", 0, 1000).is_ok());
    }
    CHECK(previous_turn == 2);
    CHECK(r.mgr->session("a1")->open_turn == 0);
    proto::ChildAgents kids;
    kids.count = 3;
    kids.labels = {"bench"};
    r.host.enqueue_stdout_all(proto::encode_driver_message(kids));
    CHECK(r.mgr->poll_session("a1", 0, 1000).is_ok());
    std::string notice;
    CHECK(r.mgr->restart_driver("a1", 4000, &notice).is_ok());
    CHECK(r.host.spawned_specs().size() == 5);
    CHECK(r.mgr->driver_pid("b1") == bo);
    CHECK(notice == "Restarting ada's 2 drivers: fresh drivers are starting. It has not been seen alive yet; this tab "
                    "says when it is ready, or why it failed.");
    notice = r.seen({"a1", "a2"}, 4001);
    CHECK(!r.mgr->session("a1")->stopped_by_person && !r.mgr->session("a2")->stopped_by_person);
    notice = r.last_notice("a1");
    CHECK(notice == "Restarting ada's 2 drivers: it ends now and starts again on the drivers file and its launcher's "
                    "files as they are now, resuming this conversation. As /stop does, everything else goes: what was queued, the wakes "
                    "and timers it set, its declarations. It is ready for your next prompt.");
    CHECK(r.mgr->session("a1")->child_count == 0);
    CHECK(r.mgr->session("a1")->return_owed == 0);
    CHECK(r.mgr->session("a1")->ended.block().rfind("[nexus: notice ended-work-", 0) == 0);
    CHECK(r.mgr->session("a1")->ended.block().find("- sub-agent or task \"bench\" of your harness: nexus ended its driver at ") != std::string::npos);
    CHECK(r.mgr->session("a2")->return_owed == 0 && r.mgr->session("a2")->ended.empty());
    CHECK(r.stops_written() == 1);
    CHECK(r.stop_written_while(3));
    for (const auto& write : r.written) {
        if (write.line.find("\"stop\"") == std::string::npos) continue;
        proto::ServerMessage msg;
        CHECK(proto::decode_server_message(write.line, msg).is_ok());
        const auto* stop = std::get_if<proto::Stop>(&msg);
        CHECK(stop && stop->turn == previous_turn);
    }
    CHECK(r.mgr->session("a1")->ended.block().find("2 unnamed sub-agents or tasks") != std::string::npos);

    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("a1", "first replacement prompt", &turn).is_ok());
    CHECK(r.written.back().spawned_then == 5);
    CHECK(r.written.back().line.find("notice ended-work-") != std::string::npos);
    CHECK(r.written.back().line.find("first replacement prompt") != std::string::npos);
    proto::Done done;
    CHECK(r.mgr->session("a1")->ended.turn == turn);
    done.turn = turn;
    done.outcome = proto::Outcome::Stopped;
    r.host.enqueue_stdout_all(proto::encode_driver_message(done));
    CHECK(r.mgr->poll_session("a1", 0, 2000).is_ok());
    // The driver spoke of the turn that carried it: the AI has it, however the turn ended (v1).
    CHECK(r.mgr->session("a1")->ended.empty());
    CHECK(r.mgr->submit_prompt("a1", "third replacement prompt").is_ok());
    CHECK(r.written.back().line.find("notice ended-work-") == std::string::npos);
    CHECK(r.mgr->submit_prompt("a2", "sibling replacement prompt").is_ok());
    CHECK(r.written.back().line.find("notice ended-work-") == std::string::npos);
    std::printf("  PASS test_restart_reaches_every_session_of_the_ai\n");
}


// Two tabs of one AI. The second session fails to start. Both stay stopped, and held mail is not written.
void test_partial_start_leaves_every_session_stopped() {
    Rig r;
    r.ends.fail_second_cwd_needle = "wren-b";
    r.add("a", "wren", Harness::Mock, "/drv/wren-a");
    r.add("b", "wren", Harness::Mock, "/drv/wren-b");
    CHECK(r.mgr->start_driver("a").is_ok());
    CHECK(r.mgr->start_driver("b").is_ok());
    CHECK(r.mgr->submit_prompt("a", "open").is_ok());
    CHECK(r.mgr->submit_prompt("a", "held mail", nullptr, true).is_ok());
    CHECK(!r.mgr->session("a")->queue.empty());
    std::string answer;
    CHECK(r.mgr->restart_driver("a", 1000, &answer).is_ok());
    CHECK(answer.find("the start failed") != std::string::npos);
    CHECK(answer.find("It is ready") == std::string::npos);
    CHECK(r.mgr->session("a")->stopped_by_person);
    CHECK(r.mgr->session("b")->stopped_by_person);
    CHECK(!r.mgr->session("a")->queue.empty());
    std::size_t held = 0;
    for (const auto& write : r.written)
        held += write.line.find("held mail") != std::string::npos ? 1 : 0;
    CHECK(held == 0);
    std::printf("  PASS test_partial_start_leaves_every_session_stopped\n");
}

// The fresh driver started. Giving it what was held failed. That is said apart from a failed start.
void test_drain_error_is_not_a_failed_start() {
    Rig r;
    r.add("ada", "ada");
    CHECK(r.mgr->start_driver("ada").is_ok());
    CHECK(r.mgr->submit_prompt("ada", "open").is_ok());
    CHECK(r.mgr->submit_prompt("ada", "held mail", nullptr, true).is_ok());
    r.ends.refuse_substring = "held mail";
    std::string answer;
    CHECK(r.mgr->restart_driver("ada", 1000, &answer).is_ok());
    CHECK(answer.find("could not be given") == std::string::npos);
    CHECK(answer.find("the start failed") == std::string::npos);
    CHECK(r.seen({"ada"}, 1001).find("It is ready for your next prompt.") != std::string::npos);
    CHECK(r.mgr->session("ada")->queue.size() == 1);
    CHECK(r.mgr->session("ada")->await_person);
    std::printf("  PASS test_drain_error_is_not_a_failed_start\n");
}


class ExitNowHost final : public ProcessHost {
public:
    class Handle final : public ProcessHandle {
    public:
        Status write_line(std::string_view) override { return Status::ok(); }
        Status close_stdin() override { return Status::ok(); }
        Status read_lines(int, std::vector<std::string>&, bool& eof) override {
            eof = true;
            return Status::ok();
        }
        ProcessExit poll_exit() override { return ProcessExit{true, 127, std::nullopt}; }
        Status terminate(bool) override { return Status::ok(); }
        std::int64_t pid() const override { return 9; }
    };
    Status spawn(const HarnessLaunchSpec&, const std::vector<int>&, std::unique_ptr<ProcessHandle>& out) override {
        out = std::make_unique<Handle>();
        return Status::ok();
    }
};

void test_fresh_driver_that_exits_is_not_ready() {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    CHECK(st::Store::open(mem, "die", st::OpenOptions{}, store).is_ok());
    ExitNowHost host;
    std::unique_ptr<DriverSessionManager> mgr;
    CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
    mgr->set_admin_authority([](const std::string&) { return true; });
    SessionConfig cfg;
    cfg.session_id = "d";
    cfg.ai_name = "d";
    cfg.harness = Harness::Mock;
    cfg.binary = "/bin/missing";
    CHECK(mgr->create_or_update_session(cfg).is_ok());
    CHECK(mgr->start_driver("d").is_ok());
    std::string answer;
    CHECK(mgr->restart_driver("d", 1000, &answer).is_ok());
    CHECK(answer.find("a fresh driver is starting") != std::string::npos);
    CHECK(mgr->poll_session("d", 0, 1001).is_ok());
    answer = mgr->session("d")->transcript.back().text;
    CHECK(answer == "Restarting d's driver: the start failed: the fresh driver exited before it was ready (status 127).");
    CHECK(mgr->session("d")->last_error_code == "start_failed");
    CHECK(mgr->session("d")->stopped_by_person);
    CHECK(!mgr->session("d")->await_person);
    std::printf("  PASS test_fresh_driver_that_exits_is_not_ready\n");
}

void test_restart_skips_a_closed_tab() {
    Rig r;
    r.add("live", "ada");
    r.add("closed", "ada");
    CHECK(r.mgr->start_driver("live").is_ok());
    CHECK(r.mgr->start_driver("closed").is_ok());
    r.mgr->set_live_session([](const std::string& sid) { return sid != "closed"; });
    const auto closed_pid = r.mgr->driver_pid("closed");
    std::string answer;
    CHECK(r.mgr->restart_driver("live", 1000, &answer).is_ok());
    CHECK(r.host.spawned_specs().size() == 3);
    CHECK(r.mgr->driver_pid("closed") == closed_pid);
    CHECK(answer.find("2 drivers") == std::string::npos);
    CHECK(r.seen({"live"}, 1001).find("It is ready for your next prompt.") != std::string::npos);
    std::printf("  PASS test_restart_skips_a_closed_tab\n");
}

// While the fresh driver starts, what the person does takes the restart's place: a prompt ends the stop and nothing
// sets the wait for the person again, and a /stop stays a stop when the fresh driver is seen after it.
void test_the_person_goes_on_while_it_starts() {
    Rig r;
    r.add("ada", "ada");
    CHECK(r.mgr->start_driver("ada").is_ok());
    std::string answer;
    CHECK(r.mgr->restart_driver("ada", 1000, &answer).is_ok());
    CHECK(r.mgr->submit_prompt("ada", "at once").is_ok());
    CHECK(r.written.back().line.find("at once") != std::string::npos);
    CHECK(r.seen({"ada"}, 1001) == "");
    CHECK(!r.mgr->session("ada")->await_person && !r.mgr->session("ada")->stopped_by_person);
    CHECK(r.mgr->session("ada")->open_turn != 0);

    CHECK(r.mgr->restart_driver("ada", 2000, &answer).is_ok());
    CHECK(r.mgr->blank_slate("ada").is_ok());
    CHECK(r.seen({"ada"}, 2001).find("It is ready") == std::string::npos);
    CHECK(r.mgr->session("ada")->stopped_by_person && !r.mgr->session("ada")->await_person);
    std::printf("  PASS test_the_person_goes_on_while_it_starts\n");
}

// Two tabs: one fresh driver is seen and then exits while the other still starts. The restart fails, by name.
void test_seen_then_gone_fails_the_restart() {
    Rig r;
    r.add("a1", "ada");
    r.add("a2", "ada");
    CHECK(r.mgr->start_driver("a1").is_ok());
    CHECK(r.mgr->start_driver("a2").is_ok());
    CHECK(r.mgr->restart_driver("a1", 1000).is_ok());
    (void)r.seen({"a1"}, 1001);
    CHECK(r.mgr->session("a1")->stopped_by_person);
    r.host.exit_all(3);
    CHECK(r.mgr->poll_session("a1", 0, 1002).is_ok());
    CHECK(r.last_notice("a1") == "Restarting ada's 2 drivers: the start failed: the fresh driver exited before it was "
                                 "ready (status 3).");
    for (const char* id : {"a1", "a2"}) {
        CHECK(r.mgr->session(id)->stopped_by_person);
        CHECK(!r.mgr->session(id)->await_person);
        CHECK(r.mgr->session(id)->last_error_code == "start_failed");
    }
    std::printf("  PASS test_seen_then_gone_fails_the_restart\n");
}

// A fresh driver that says nothing for the start's budget fails the restart and is ended; the next prompt starts one.
void test_a_silent_fresh_driver_fails_the_restart() {
    Rig r;
    r.add("ada", "ada");
    CHECK(r.mgr->restart_driver("ada", 1000).is_ok());
    const auto fresh = r.mgr->driver_pid("ada");
    CHECK(r.mgr->poll_session("ada", 0, 1001).is_ok());
    CHECK(r.mgr->poll_session("ada", 0, 46'000).is_ok());
    CHECK(r.mgr->session("ada")->driver_alive);
    CHECK(r.mgr->poll_session("ada", 0, 46'001).is_ok());
    CHECK(r.last_notice("ada") == "Restarting ada's driver: the start failed: the fresh driver said nothing for 45 s.");
    CHECK(r.ends.ended.count(fresh) == 1);
    CHECK(r.mgr->session("ada")->stopped_by_person);
    CHECK(r.mgr->submit_prompt("ada", "again").is_ok());
    CHECK(r.mgr->session("ada")->open_turn != 0);
    std::printf("  PASS test_a_silent_fresh_driver_fails_the_restart\n");
}

// A driver that will not take the stop line is ended by /stop, and by /restart, which then starts a fresh one.
void test_a_driver_that_will_not_take_the_stop_is_ended() {
    Rig r;
    r.add("ada", "ada");
    CHECK(r.mgr->start_driver("ada").is_ok());
    CHECK(r.mgr->submit_prompt("ada", "a turn").is_ok());
    const auto first = r.mgr->driver_pid("ada");
    r.ends.refuse_substring = "\"stop\"";
    CHECK(r.mgr->blank_slate("ada").is_ok());
    CHECK(r.ends.ended.count(first) == 1);
    CHECK(r.mgr->session("ada")->open_turn == 0 && !r.mgr->session("ada")->driver_alive);
    CHECK(r.last_notice("ada").rfind("This turn was ended by the stop: ", 0) == 0);

    CHECK(r.mgr->submit_prompt("ada", "another").is_ok());
    const auto second = r.mgr->driver_pid("ada");
    CHECK(second != first);
    std::string answer;
    CHECK(r.mgr->restart_driver("ada", 1000, &answer).is_ok());
    CHECK(answer.find("the start failed") == std::string::npos);
    CHECK(r.ends.ended.count(second) == 1);
    CHECK(r.mgr->driver_pid("ada") != second);
    CHECK(r.seen({"ada"}, 1001).find("It is ready for your next prompt.") != std::string::npos);
    std::printf("  PASS test_a_driver_that_will_not_take_the_stop_is_ended\n");
}

// The person's empty Enter while a restart is starting is its end, as a prompt is: the fresh driver, once seen, does not
// put the AI back to waiting for the person, in either tab.
void test_an_empty_enter_ends_a_pending_restart() {
    Rig r;
    r.add("a1", "wren");
    r.add("a2", "wren");
    CHECK(r.mgr->restart_driver("a1", 1000).is_ok());
    CHECK(r.mgr->session("a1")->stopped_by_person);
    CHECK(r.mgr->end_stop_by_person("a1", 1001).is_ok());
    CHECK(r.mgr->end_stop_by_person("a2", 1001).is_ok());
    (void)r.seen({"a1", "a2"}, 1002);
    for (const char* id : {"a1", "a2"})
        CHECK(!r.mgr->session(id)->stopped_by_person && !r.mgr->session(id)->await_person);
    std::printf("  PASS test_an_empty_enter_ends_a_pending_restart\n");
}

// /clear ends one fresh driver before either has answered. The surviving
// driver's greeting cannot establish readiness for the pair.
void test_clear_during_restart_cannot_report_both_tabs_ready() {
    for (bool clear_requester : {false, true}) {
        Rig r;
        r.add("a1", "wren");
        r.add("a2", "wren");
        std::string answer;
        CHECK(r.mgr->restart_driver("a1", 1000, &answer).is_ok());
        CHECK(answer.find("fresh drivers are starting") != std::string::npos);
        CHECK(r.mgr->session("a1")->driver_alive && r.mgr->session("a2")->driver_alive);
        const char* cleared = clear_requester ? "a1" : "a2";
        CHECK(r.mgr->clear_session_context(cleared).is_ok());
        CHECK(!r.mgr->session(cleared)->driver_alive);
        (void)r.seen({clear_requester ? "a2" : "a1"}, 1001);
        const auto notice = r.last_notice("a1");
        CHECK(notice.find("It is ready for your next prompt.") == std::string::npos);
        CHECK(notice.find("the start failed") != std::string::npos);
        CHECK(notice.find("cleared") != std::string::npos);
        for (const char* id : {"a1", "a2"})
            CHECK(r.mgr->session(id)->stopped_by_person && !r.mgr->session(id)->await_person);
    }
    std::printf("  PASS test_clear_during_restart_cannot_report_both_tabs_ready\n");
}

// An old driver that takes its time to go: the fresh one is started only once it has gone, never beside it.
void test_the_fresh_driver_waits_for_the_old_one_to_go() {
    Rig r;
    r.add("ada", "ada");
    CHECK(r.mgr->start_driver("ada").is_ok());
    CHECK(r.mgr->submit_prompt("ada", "a turn").is_ok());
    r.ends.ignore_term = true;
    std::string answer;
    CHECK(r.mgr->restart_driver("ada", 1000, &answer).is_ok());
    CHECK(answer.find("a fresh driver is starting") != std::string::npos);
    CHECK(r.mgr->poll_session("ada", 0, 1199).is_ok());
    CHECK(r.host.spawned_specs().size() == 1);
    CHECK(r.mgr->session("ada")->stopped_by_person);
    CHECK(r.mgr->poll_session("ada", 0, 1200).is_ok());  // its grace is over: KILLed, then the fresh one
    CHECK(r.host.spawned_specs().size() == 2);
    CHECK(r.ends.beside == 0);
    CHECK(r.seen({"ada"}, 1201).find("It is ready for your next prompt.") != std::string::npos);

    // The person's prompt does not wait for the grace: the old driver is KILLed first.
    CHECK(r.mgr->restart_driver("ada", 2000, &answer).is_ok());
    CHECK(r.host.spawned_specs().size() == 2);
    CHECK(r.mgr->submit_prompt("ada", "at once", nullptr, false, 2001).is_ok());
    CHECK(r.host.spawned_specs().size() == 3);
    CHECK(r.ends.beside == 0);
    CHECK(r.mgr->session("ada")->open_turn != 0);

    // Two tabs: a prompt in one while both old drivers still end ends the restart, not the start the other is owed.
    Rig two;
    two.add("a1", "wren");
    two.add("a2", "wren");
    CHECK(two.mgr->start_driver("a1").is_ok());
    CHECK(two.mgr->start_driver("a2").is_ok());
    two.ends.ignore_term = true;
    CHECK(two.mgr->restart_driver("a1", 1000).is_ok());
    CHECK(two.mgr->submit_prompt("a1", "at once", nullptr, false, 1001).is_ok());
    CHECK(two.host.spawned_specs().size() == 3);
    CHECK(!two.mgr->session("a2")->driver_alive);
    CHECK(two.mgr->end_stop_by_person("a2", 1001).is_ok());
    CHECK(two.mgr->poll_session("a2", 0, 1200).is_ok());
    CHECK(two.host.spawned_specs().size() == 4);
    CHECK(two.mgr->session("a2")->driver_alive && !two.mgr->session("a2")->stopped_by_person);
    // A /stop takes the owed start back.
    CHECK(two.mgr->restart_driver("a1", 2000).is_ok());
    CHECK(two.mgr->blank_slate("a1").is_ok());
    CHECK(two.mgr->blank_slate("a2").is_ok());
    CHECK(two.mgr->poll_session("a1", 0, 2500).is_ok());
    CHECK(two.mgr->poll_session("a2", 0, 2500).is_ok());
    CHECK(two.host.spawned_specs().size() == 4);
    CHECK(two.mgr->session("a1")->stopped_by_person && two.mgr->session("a2")->stopped_by_person);
    std::printf("  PASS test_the_fresh_driver_waits_for_the_old_one_to_go\n");
}

// A failed stop write parks the old driver. The person's next prompt can
// shorten the grace, but a refused force request leaves that driver alive.
void test_refused_force_stop_keeps_the_replacement_waiting() {
    Rig r;
    r.add("ada", "ada");
    CHECK(r.mgr->submit_prompt("ada", "old turn", nullptr, false, 1000).is_ok());
    const auto old = r.mgr->driver_pid("ada");
    r.ends.refuse_substring = "\"stop\"";
    r.ends.ignore_term = true;
    r.ends.refuse_force = true;
    CHECK(r.mgr->blank_slate("ada").is_ok());
    CHECK(r.ends.terms == 1 && r.ends.running.count(old) == 1);
    CHECK(!r.mgr->session("ada")->driver_alive && r.mgr->session("ada")->stopped_by_person);

    CHECK(r.mgr->submit_prompt("ada", "next turn", nullptr, false, 1001).is_ok());
    CHECK(r.ends.kills > 0 && r.ends.running.count(old) == 1);
    CHECK(r.ends.beside == 0 && r.host.spawned_specs().size() == 1);
    const auto* waiting = r.mgr->session("ada");
    CHECK(waiting->open_turn == 0 && waiting->queue.size() == 1 && waiting->queue.front().text == "next turn");
    CHECK(r.mgr->driver_not_ready("ada"));
    CHECK(r.mgr->poll_session("ada", 0, 1200).is_ok());
    CHECK(r.ends.beside == 0 && r.host.spawned_specs().size() == 1);
    r.ends.refuse_force = false;
    CHECK(r.mgr->poll_session("ada", 0, 1201).is_ok());
    CHECK(r.mgr->poll_session("ada", 0, 1202).is_ok());
    CHECK(r.ends.ended.count(old) == 1 && r.ends.beside == 0 && r.host.spawned_specs().size() == 2);
    CHECK(r.mgr->session("ada")->open_turn != 0 && r.mgr->session("ada")->queue.empty());
    std::size_t writes = 0;
    for (const auto& w : r.written) {
        if (w.line.find("next turn") == std::string::npos) continue;
        CHECK(w.spawned_then == 2);
        ++writes;
    }
    CHECK(writes == 1);
    std::printf("  PASS test_refused_force_stop_keeps_the_replacement_waiting\n");
}

std::string open_id(const Rig& r, const char* method) {
    for (auto it = r.written.rbegin(); it != r.written.rend(); ++it) {
        JsonValue v;
        if (parse_json(it->line, v).is_ok() && v.get_str("method") == std::string(method) && v.get("id"))
            return v.get("id")->dump();
    }
    CHECK(false);
    return {};
}

// A harness that opens its session before its first prompt is ready when that open is answered, not at its first line;
// one that has lost the session is given a new one; one that says it is signed out is held for the sign-in.
void test_restart_of_the_harnesses_that_open_a_session() {
    for (const Harness h : {Harness::Grok, Harness::Antigravity, Harness::Muse}) {
        const char* fresh = h == Harness::Muse ? "session/start" : "session/new";
        // Muse asks before its open and after it, one thing after another (muse_host.cpp): answered as they come.
        const auto settle = [&](Rig& r, std::uint64_t now) {
            for (int i = 0; h == Harness::Muse && i < muse_answers::kStartPolls; ++i) {
                JsonValue v;
                CHECK(parse_json(r.written.back().line, v).is_ok());
                const auto method = v.get_str("method").value_or("");
                if (method == "session/start" || method == "session/resume") return;
                for (const auto& l : muse_answers::at_start(r.written.back().line, "s-1")) r.host.enqueue_stdout_all(l);
                CHECK(r.mgr->poll_session("ai", 0, now).is_ok());
            }
        };
        const auto answer = [&](Rig& r, const std::string& id) {
            r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + id +
                                      R"(,"result":{"sessionId":"s-1","session":{"sessionId":"s-1"}}})");
        };
        Rig r;
        r.add("ai", "ai", h);
        CHECK(r.mgr->start_driver("ai").is_ok());
        settle(r, 890);
        answer(r, open_id(r, fresh));
        CHECK(r.mgr->poll_session("ai", 0, 900).is_ok());
        settle(r, 901);
        CHECK(r.mgr->session("ai")->vendor_session_id == "s-1");
        CHECK(r.mgr->restart_driver("ai", 1000).is_ok());
        r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","method":"walk/noise","params":{}})");
        CHECK(r.mgr->poll_session("ai", 0, 1001).is_ok());
        CHECK(r.mgr->session("ai")->stopped_by_person);
        const char* reopen = h == Harness::Muse ? "session/resume" : "session/load";
        settle(r, 1001);
        r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + open_id(r, reopen) +
                                  R"(,"error":{"code":-32602,"message":"Session not found: s-1"}})");
        CHECK(r.mgr->poll_session("ai", 0, 1002).is_ok());
        CHECK(r.mgr->session("ai")->driver_alive);
        CHECK(r.last_notice("ai").find("could not find the saved conversation") != std::string::npos);
        // The new conversation has none of the standing instructions: Grok's and Muse's are owed to its first prompt.
        CHECK(r.mgr->session("ai")->instructions_owed == (h != Harness::Antigravity));
        answer(r, open_id(r, fresh));
        CHECK(r.mgr->poll_session("ai", 0, 1003).is_ok());
        settle(r, 1004);
        CHECK(r.last_notice("ai").find("It is ready for your next prompt.") != std::string::npos);
        CHECK(r.mgr->session("ai")->await_person);

        CHECK(r.mgr->restart_driver("ai", 2000).is_ok());
        settle(r, 2000);
        r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + open_id(r, reopen) +
                                  R"(,"error":{"code":-32000,"message":"Authentication required."}})");
        (void)r.mgr->poll_session("ai", 0, 2001);
        CHECK(r.mgr->session("ai")->sign_in_held);
        CHECK(r.last_notice("ai").find("the start failed: The harness refused ") != std::string::npos);
        CHECK(r.mgr->session("ai")->stopped_by_person);
        // The person signed in and prompts, a /clear between or not: the open is tried again.
        if (h == Harness::Muse) CHECK(r.mgr->clear_session_context("ai").is_ok());
        CHECK(r.mgr->submit_prompt("ai", "signed in now", nullptr, false, 2002).is_ok());
        CHECK(!r.mgr->session("ai")->sign_in_held && r.mgr->session("ai")->driver_alive);
    }
    std::printf("  PASS test_restart_of_the_harnesses_that_open_a_session\n");
}

// Claude's refusal of nexus's initialize, or a warning that is no protocol, does not make it ready.
void test_a_claude_that_refuses_initialize_is_not_ready() {
    Rig r;
    r.add("cl", "cl", Harness::Claude);
    CHECK(r.mgr->restart_driver("cl", 1000).is_ok());
    r.host.enqueue_stdout_all("warning: something is off");
    r.host.enqueue_stdout_all(
        R"({"type":"control_response","response":{"subtype":"error","request_id":"1","error":"bad settings"}})");
    CHECK(r.mgr->poll_session("cl", 0, 1001).is_ok());
    CHECK(r.mgr->session("cl")->stopped_by_person);
    r.host.exit_all(1);
    CHECK(r.mgr->poll_session("cl", 0, 1002).is_ok());
    CHECK(r.last_notice("cl").find("exited before it was ready (status 1)") != std::string::npos);

    CHECK(r.mgr->restart_driver("cl", 2000).is_ok());
    r.host.enqueue_stdout_all(
        R"({"type":"control_response","response":{"subtype":"success","request_id":"1","response":{}}})");
    CHECK(r.mgr->poll_session("cl", 0, 2001).is_ok());
    CHECK(r.mgr->session("cl")->await_person);
    std::printf("  PASS test_a_claude_that_refuses_initialize_is_not_ready\n");
}

// The starts of an AI that waits for its definition and its account's login (start_gate.cpp). Claude, two tabs; what the
// engine and the login's holder answer is given by hand.
struct Gated : Rig {
    std::map<std::string, DriverSessionManager::StartAnswer> login;  // by account; Waits when not there
    int asked = 0;

    Gated() {
        for (const char* id : {"w1", "w2"}) {
            add(id, "wren", Harness::Claude);
            SessionConfig cfg = mgr->session(id)->config;
            cfg.account = std::string("account-") + id;
            CHECK(mgr->create_or_update_session(cfg).is_ok());
        }
        mgr->set_definition_required([](const std::string& ai) { return ai == "wren"; });
        mgr->set_login_gate([this](const SessionConfig& cfg, std::string& why) {
            ++asked;
            why = "the login of " + cfg.account + " is refused";
            const auto at = login.find(cfg.account);
            return at == login.end() ? DriverSessionManager::StartAnswer::Waits : at->second;
        });
    }
    std::size_t spawns() const { return host.spawned_specs().size(); }
    Status land(const char* id, const Status& read = Status::ok()) {
        (void)mgr->take_wanted_definitions();
        CommittedInstructionsResult def;
        def.prompt_text = "You are a made-up AI.";
        def.commit_sha = std::string(40, 'a');
        return mgr->definition_landed(id, read, def, 1000);
    }
    Status answer(const char* id, DriverSessionManager::StartAnswer a) {
        const std::string account = std::string("account-") + id;
        login[account] = a;
        return mgr->login_answered(account, 1000);
    }
    void up(std::uint64_t now) {
        host.enqueue_stdout_all(
            R"({"type":"control_response","response":{"subtype":"success","request_id":"1","response":{}}})");
        for (const char* id : {"w1", "w2"}) CHECK(mgr->poll_session(id, 0, now).is_ok());
    }
};

void test_a_restart_waits_for_what_its_starts_need() {
    using Answer = DriverSessionManager::StartAnswer;
    Gated r;
    std::string said;
    CHECK(r.mgr->restart_driver("w1", 1000, &said).is_ok());
    CHECK(said.find("fresh drivers are starting") != std::string::npos);
    CHECK(r.spawns() == 0 && r.asked == 0 && r.mgr->start_waits("w1") && r.mgr->start_waits("w2"));
    // The definition first, then the login, each tab by itself; the wait has no driver to be silent, however long.
    CHECK(r.land("w1").is_ok());
    CHECK(r.asked == 1 && r.spawns() == 0 && r.mgr->start_waits("w1"));
    r.up(100'000);
    CHECK(r.mgr->start_waits("w1") && r.mgr->start_waits("w2") && r.mgr->session("w1")->stopped_by_person);
    CHECK(r.answer("w1", Answer::Ready).is_ok());
    CHECK(r.spawns() == 1 && !r.mgr->start_waits("w1") && r.mgr->start_waits("w2"));
    r.up(100'001);
    CHECK(r.mgr->session("w1")->stopped_by_person);  // the other one is not there yet
    r.login["account-w2"] = Answer::Ready;
    CHECK(r.land("w2").is_ok());
    CHECK(r.spawns() == 2);
    r.up(100'002);
    for (const char* id : {"w1", "w2"}) CHECK(r.mgr->session(id)->await_person && !r.mgr->session(id)->stopped_by_person);
    std::printf("  PASS test_a_restart_waits_for_what_its_starts_need\n");
}

void test_a_refused_need_fails_the_whole_restart() {
    using Answer = DriverSessionManager::StartAnswer;
    Gated r;
    CHECK(r.mgr->restart_driver("w1", 1000).is_ok());
    CHECK(!r.land("w2", Status::refused("no definition for wren")).is_ok());
    for (const char* id : {"w1", "w2"}) {
        CHECK(r.mgr->session(id)->stopped_by_person && !r.mgr->start_waits(id));
        CHECK(r.mgr->session(id)->last_error_message == "no definition for wren");
    }
    CHECK(r.last_notice("w1").find("the start failed: no definition for wren.") != std::string::npos);
    // What the other tab waited for comes after all: it starts nothing.
    r.login["account-w1"] = Answer::Ready;
    CHECK(r.land("w1").is_ok());
    CHECK(r.mgr->login_answered("account-w1", 1001).is_ok());
    r.up(1002);
    CHECK(r.spawns() == 0 && r.mgr->session("w1")->stopped_by_person);

    // The login's refusal is one as well.
    CHECK(r.mgr->restart_driver("w1", 2000).is_ok());
    CHECK(r.land("w1").is_ok());
    r.login["account-w2"] = Answer::Refused;
    CHECK(r.spawns() == 1);
    CHECK(!r.land("w2").is_ok());
    CHECK(r.last_notice("w1").find("the start failed: the login of account-w2 is refused.") != std::string::npos);
    CHECK(r.mgr->session("w1")->stopped_by_person && r.mgr->session("w2")->stopped_by_person);
    std::printf("  PASS test_a_refused_need_fails_the_whole_restart\n");
}

void test_a_prompt_waits_with_its_start() {
    using Answer = DriverSessionManager::StartAnswer;
    Gated r;
    std::uint64_t turn = 9;
    CHECK(r.mgr->submit_prompt("w1", "first", &turn).is_ok());
    CHECK(turn == 0 && r.spawns() == 0 && r.mgr->session("w1")->queue.size() == 1);
    CHECK(r.land("w1").is_ok());
    // Another account's answer is not this one's. This one's refusal keeps the prompt and says why.
    CHECK(r.answer("w2", Answer::Ready).is_ok());
    CHECK(r.mgr->start_waits("w1") && r.spawns() == 0);
    CHECK(!r.answer("w1", Answer::Refused).is_ok());
    CHECK(!r.mgr->start_waits("w1") && r.mgr->session("w1")->queue.size() == 1);
    CHECK(r.last_notice("w1").find("the login of account-w1 is refused") != std::string::npos);
    CHECK(r.mgr->session("w1")->failed_starts == 0 && r.mgr->session("w1")->driver_down);  // refused: no failure

    // The next prompt tries again; a definition is read again for it, and the prompts go in order.
    r.login.erase("account-w1");
    CHECK(r.mgr->submit_prompt("w1", "second").is_ok());
    CHECK(r.mgr->start_waits("w1") && r.mgr->session("w1")->queue.size() == 2);
    CHECK(r.land("w1").is_ok());
    CHECK(r.answer("w1", Answer::Ready).is_ok());
    CHECK(r.spawns() == 1 && r.mgr->session("w1")->open_turn != 0 && r.mgr->session("w1")->queue.size() == 1);
    CHECK(r.mgr->session("w1")->queue.front().text == "second");

    // A stop ends the wait: the answers that come after it start nothing.
    CHECK(r.mgr->submit_prompt("w2", "never sent").is_ok());
    CHECK(r.mgr->start_waits("w2"));
    CHECK(r.mgr->blank_slate("w2").is_ok());
    CHECK(!r.mgr->start_waits("w2"));
    CHECK(r.land("w2").is_ok());
    CHECK(r.mgr->login_answered("account-w2", 1001).is_ok());
    CHECK(r.spawns() == 1 && r.mgr->session("w2")->queue.empty() && r.mgr->session("w2")->stopped_by_person);
    std::printf("  PASS test_a_prompt_waits_with_its_start\n");
}

// One tab's old driver has gone and its start is refused while the other's is still going: that one's start is not owed
// any more either, and the AI stays stopped.
void test_a_refusal_ends_the_start_the_other_tab_is_owed() {
    using Answer = DriverSessionManager::StartAnswer;
    Gated r;
    for (const char* id : {"w1", "w2"}) {
        r.login[std::string("account-") + id] = Answer::Ready;
        CHECK(r.mgr->start_driver(id).is_ok());
        CHECK(r.land(id).is_ok());
    }
    CHECK(r.spawns() == 2);
    r.ends.ignore_term = true;
    CHECK(r.mgr->restart_driver("w1", 2000).is_ok());
    CHECK(!r.mgr->start_waits("w1") && !r.mgr->start_waits("w2"));
    CHECK(r.mgr->poll_session("w1", 0, 2300).is_ok());  // both are KILLed; only w1's poll sees it
    CHECK(r.mgr->start_waits("w1") && !r.mgr->start_waits("w2"));
    CHECK(!r.land("w1", Status::refused("no definition for wren")).is_ok());
    for (std::uint64_t now = 2301; now < 2306; ++now) {
        for (const char* id : {"w1", "w2"}) CHECK(r.mgr->poll_session(id, 0, now).is_ok());
    }
    CHECK(r.spawns() == 2 && !r.mgr->start_waits("w2"));
    CHECK(r.mgr->session("w2")->stopped_by_person && r.mgr->session("w2")->failed_starts == 0);
    std::printf("  PASS test_a_refusal_ends_the_start_the_other_tab_is_owed\n");
}

// A start refused at once ends as one that waited does: said once, no failure, and not tried again at every poll.
void test_a_start_refused_at_once_is_tried_once() {
    Gated r;
    r.mgr->set_start_refusal([](const SessionConfig&) { return std::string("it belongs on another machine"); });
    CHECK(r.mgr->submit_prompt("w1", "first").is_ok());
    const auto notices = [&] {
        std::size_t n = 0;
        for (const auto& t : r.mgr->session("w1")->transcript) n += t.text.find("another machine") != std::string::npos ? 1 : 0;
        return n;
    };
    for (std::uint64_t now = 1001; now < 1010; ++now) CHECK(r.mgr->poll_session("w1", 0, now).is_ok());
    CHECK(notices() == 1 && r.mgr->session("w1")->failed_starts == 0 && !r.mgr->session("w1")->starts_held);
    CHECK(r.mgr->session("w1")->queue.size() == 1 && r.mgr->session("w1")->driver_down);
    // The next prompt tries again, and what waited goes first.
    r.mgr->set_start_refusal(nullptr);
    r.login["account-w1"] = DriverSessionManager::StartAnswer::Ready;
    CHECK(r.mgr->submit_prompt("w1", "second").is_ok());
    CHECK(r.land("w1").is_ok());
    CHECK(r.spawns() == 1 && r.mgr->session("w1")->open_turn != 0 && r.mgr->session("w1")->queue.size() == 1);
    CHECK(r.mgr->session("w1")->queue.front().text == "second");
    std::printf("  PASS test_a_start_refused_at_once_is_tried_once\n");
}

// The same for a queue that no prompt tries: the driver exits after its turn and the next one is refused. Said once,
// and a login that lands on the account tries what waited again.
void test_a_queue_refused_after_an_exit_says_so() {
    Gated r;
    r.mgr->set_definition_required(nullptr);
    r.login["account-w1"] = DriverSessionManager::StartAnswer::Ready;
    CHECK(r.mgr->submit_prompt("w1", "first").is_ok());
    CHECK(r.spawns() == 1 && r.mgr->session("w1")->open_turn != 0);
    CHECK(r.mgr->submit_prompt("w1", "second").is_ok());
    r.mgr->set_start_refusal([](const SessionConfig&) { return std::string("not logged in, made up"); });
    r.host.enqueue_stdout_all(R"({"type":"result","is_error":false,"result":"done"})");
    r.host.exit_all(0);
    for (std::uint64_t now = 1001; now < 1012; ++now) (void)r.mgr->poll_session("w1", 0, now);
    std::size_t said = 0;
    for (const auto& t : r.mgr->session("w1")->transcript) said += t.text.find("made up") != std::string::npos ? 1 : 0;
    // A login refusal after a clean turn parks the queue without spending a failed-start attempt.
    CHECK(said == 1 && r.mgr->session("w1")->driver_down);
    CHECK(r.mgr->session("w1")->failed_starts == 0 && !r.mgr->session("w1")->starts_held);
    CHECK(r.mgr->session("w1")->queue.size() == 1);
    r.mgr->set_start_refusal(nullptr);
    (void)r.mgr->clear_account_sign_in_hold("account-w1", 1020);
    CHECK(r.spawns() == 2 && r.mgr->session("w1")->open_turn != 0 && r.mgr->session("w1")->queue.empty());
    std::printf("  PASS test_a_queue_refused_after_an_exit_says_so\n");
}

// A tab closed while its start waits has no driver from it, and its refusal is not its AI's.
void test_a_closed_tab_waits_for_nothing() {
    Gated r;
    std::set<std::string> closed;
    r.mgr->set_live_session([&](const std::string& id) { return closed.count(id) == 0; });
    CHECK(r.mgr->restart_driver("w1", 1000).is_ok());
    closed.insert("w2");
    (void)r.land("w2", Status::refused("no definition for wren"));
    CHECK(r.mgr->start_waits("w1") && !r.mgr->start_waits("w2"));
    r.login["account-w1"] = DriverSessionManager::StartAnswer::Ready;
    CHECK(r.land("w1").is_ok());
    CHECK(r.spawns() == 1);
    std::printf("  PASS test_a_closed_tab_waits_for_nothing\n");
}

// Every session's record in one commit; a start in the middle of it stores what came before it first.
void test_one_commit_for_many_sessions() {
    Rig r;
    const auto seq = [&] {
        std::uint64_t at = 0;
        CHECK(r.store->transact([](st::Transaction& tx) { return tx.put("test.mark", "m", st::Bytes{}, st::SchemaVersion{1, 0, 1}); }, &at).is_ok());
        return at;
    };
    const auto before = seq();
    CHECK(r.mgr->in_one_commit([&] {
        for (const char* id : {"a", "b", "c"}) r.add(id, "ada");
        return Status::ok();
    }).is_ok());
    CHECK(seq() == before + 2);
    CHECK(r.mgr->in_one_commit([&] {
        r.add("d", "ada");
        CHECK(r.mgr->start_driver("a").is_ok());
        CHECK(r.store->get(std::string(DriverSessionManager::kSessionKind), "d").has_value());
        r.add("e", "ada");
        CHECK(!r.store->get(std::string(DriverSessionManager::kSessionKind), "e").has_value());
        return Status::ok();
    }).is_ok());
    CHECK(r.store->get(std::string(DriverSessionManager::kSessionKind), "e").has_value());
    std::printf("  PASS test_one_commit_for_many_sessions\n");
}

// An AI with fleet admin restarts one whose harness takes in nothing (v1 notes_test.cpp stalledTurnShownAndRestarted): the
// message written into the wedged turn and never taken in is given to the fresh driver, behind the word of who restarted it.
void test_an_admins_restart_gives_untaken_mail_again() {
    Rig r;
    r.add("cl", "cl", Harness::Claude);
    CHECK(r.mgr->start_driver("cl").is_ok());
    r.host.enqueue_stdout_all(R"({"type":"system","subtype":"init","session_id":"vend-1"})");
    CHECK(r.mgr->poll_session("cl", 0, 1000).is_ok());
    CHECK(r.mgr->submit_prompt("cl", "long work").is_ok());
    CHECK(r.mgr->steer_open_turn("cl", "never-taken-in", false, nullptr, 1100).is_ok());
    CHECK(r.mgr->steer_open_turn("cl", "the-persons-own", true, nullptr, 1200).is_ok());
    const auto written = [&](const char* words, std::size_t spawned) {
        return std::count_if(r.written.begin(), r.written.end(), [&](const Written& w) {
            return w.spawned_then == spawned && w.line.find(words) != std::string::npos;
        });
    };
    CHECK(written("never-taken-in", 1) == 1 && r.mgr->session("cl")->in_flight_steers.size() == 2);
    CHECK(r.mgr->admin_restart_ends("cl").find("turn 1 stopped; its driver (pid ") == 0);
    CHECK(r.mgr->restart_by_admin("cl", "ada restarted you.", false, 2000).is_ok());
    const SessionSnapshot& cl = *r.mgr->session("cl");
    CHECK(!cl.stopped_by_person && !cl.await_person && cl.queue.size() == 1 && cl.queue.front().text == "never-taken-in");
    for (std::uint64_t now = 2100; now < 12000; now += 1000) CHECK(r.mgr->poll_session("cl", 0, now).is_ok());
    CHECK(r.host.spawned_specs().size() == 2 && cl.vendor_session_id == "vend-1");
    CHECK(written("never-taken-in", 2) == 1 && written("ada restarted you.", 2) == 1 && written("the-persons-own", 2) == 0);
    std::printf("  PASS test_an_admins_restart_gives_untaken_mail_again\n");
}

// With nothing that waits no driver is started; and a hold for a sign-in is the person's alone to end.
void test_an_admin_never_passes_a_sign_in() {
    Rig r;
    r.add("ada", "ada");
    CHECK(r.mgr->start_driver("ada").is_ok());
    CHECK(r.mgr->restart_by_admin("ada", "bo restarted you.", false, 1000).is_ok());
    for (std::uint64_t now = 1100; now < 9000; now += 1000) CHECK(r.mgr->poll_session("ada", 0, now).is_ok());
    CHECK(r.host.spawned_specs().size() == 1 && r.mgr->down_why("ada").empty());
    sign_in_held(r, "si");
    const auto spawned = r.host.spawned_specs().size();
    bool starts = true;
    CHECK(r.mgr->admin_start_says("si", starts).find("needs a sign-in, which only the person can give") != std::string::npos);
    CHECK(!starts && r.mgr->start_by_admin("si", "bo", 10000).is_ok());
    CHECK(r.mgr->restart_by_admin("si", "bo restarted you.", false, 10000).is_ok());
    for (std::uint64_t now = 10100; now < 19000; now += 1000) CHECK(r.mgr->poll_session("si", 0, now).is_ok());
    CHECK(r.mgr->session("si")->sign_in_held && r.host.spawned_specs().size() == spawned);
    std::printf("  PASS test_an_admin_never_passes_a_sign_in\n");
}

} // namespace

// The server stops: its drivers get v1's time, all at once, by a clock the test holds (driver_ending.h).
void test_the_servers_stop_gives_each_driver_its_time() {
    enum class Kind { polite, slow, deaf };
    for (const Kind kind : {Kind::polite, Kind::slow, Kind::deaf}) {
        const bool deaf = kind == Kind::deaf;
        Rig r;
        r.add("ada", "ada");
        r.add("bob", "bob");
        CHECK(r.mgr->submit_prompt("ada", "work", nullptr, false, 1).is_ok());
        CHECK(r.mgr->submit_prompt("bob", "work", nullptr, false, 1).is_ok());
        CHECK(r.ends.running.size() == 2);
        r.ends.ignore_term = deaf;
        r.ends.ends_on_close = kind == Kind::polite;
        r.ends.ended.clear();
        r.ends.terms = r.ends.kills = 0;
        std::uint64_t now = 50000, ended_at = 0;
        r.mgr->end_drivers([&] { return now; }, [&](int ms) {
            now += static_cast<std::uint64_t>(ms);
            if (ended_at == 0 && r.ends.running.empty()) ended_at = now;
        });
        if (ended_at == 0) ended_at = now;
        CHECK(r.ends.running.empty() && r.ends.ended.size() == 2);
        // SIGTERM after 2 s, and SIGKILL 2 s after that for one that is deaf to it; both together, not one by one.
        const std::uint64_t took = ended_at - 50000;
        if (kind == Kind::polite) CHECK(took <= 20 && r.ends.terms == 0);      // it needed no signal
        if (kind == Kind::slow) CHECK(took >= 2000 && took <= 2050 && r.ends.terms == 2);
        if (deaf) CHECK(took >= 4000 && took <= 4050 && r.ends.terms == 2);
        // Once it is over nothing is signalled any more: its process id may be another's by then.
        CHECK(r.ends.kills == (deaf ? 2 : 0));
        const int signals = r.ends.terms + r.ends.kills;
        r.mgr->shutdown();
        CHECK(r.ends.terms + r.ends.kills == signals);
    }
}

void test_server_stop_records_accepted_force_stop() {
    for (bool force_accepted : {true, false}) {
        Rig r;
        r.add("idle", "ada");
        r.add("active", "ada");
        std::uint64_t turn = 0;
        CHECK(r.mgr->submit_prompt("idle", "finish this", &turn, false, 1).is_ok());
        proto::Done done;
        done.turn = turn;
        done.outcome = proto::Outcome::Ok;
        r.host.enqueue_stdout_all(proto::encode_driver_message(done));
        CHECK(r.mgr->poll_session("idle", 0, 2).is_ok());
        CHECK(r.mgr->session("idle")->open_turn == 0);
        CHECK(r.mgr->submit_prompt("active", "still working", &turn, false, 3).is_ok());
        r.ends.ends_on_close = false;
        r.ends.ignore_term = true;
        r.ends.delay_force_exit = true;
        r.ends.refuse_force = !force_accepted;
        std::uint64_t now = 50000;
        r.mgr->end_drivers([&] { return now; }, [&](int ms) { now += static_cast<std::uint64_t>(ms); });
        CHECK(r.ends.terms == 2 && r.ends.kills == 2);

        for (const char* id : {"idle", "active"}) {
            st::Bytes raw;
            SessionSnapshot saved;
            CHECK(r.store->try_get_bytes(DriverSessionManager::kSessionKind, id, raw));
            CHECK(decode_session_record(st::ByteSpan(raw), saved).is_ok());
            CHECK(saved.durable_live == !force_accepted);
            CHECK((saved.last_driver_pid == 0) == force_accepted);
            CHECK(saved.open_turn == (std::string_view(id) == "active" ? turn : 0));
        }
        r.mgr.reset();
        CHECK(DriverSessionManager::open(*r.store, r.ends, "srv1", "/srv", r.mgr).is_ok());
        CHECK(r.mgr->session("idle")->return_owed == (force_accepted ? 0 : 1));
        CHECK(r.mgr->session("active")->return_owed == 1);
    }
}

// An idle driver owes no cut turn. Only the unobserved exit can account for its RETURNED notice.
void test_refused_force_preserves_live_driver_on_both_shutdown_paths() {
    for (const bool ordered : {true, false}) {
        Rig r;
        r.add("idle", "ada");
        std::uint64_t turn = 0;
        CHECK(r.mgr->submit_prompt("idle", "finish this", &turn, false, 1).is_ok());
        proto::Done done;
        done.turn = turn;
        done.outcome = proto::Outcome::Ok;
        r.host.enqueue_stdout_all(proto::encode_driver_message(done));
        CHECK(r.mgr->poll_session("idle", 0, 2).is_ok());
        const auto pid = r.mgr->driver_pid("idle");
        CHECK(pid > 0 && r.mgr->session("idle")->open_turn == 0);

        r.ends.ends_on_close = false;
        r.ends.ignore_term = true;
        r.ends.refuse_force = true;
        if (ordered) {
            std::uint64_t now = 50000;
            r.mgr->end_drivers([&] { return now; }, [&](int ms) { now += static_cast<std::uint64_t>(ms); });
        }
        r.mgr->shutdown();
        CHECK(r.ends.terms == 1 && r.ends.kills == 1 && r.ends.running.count(pid) == 1);
        st::Bytes raw;
        SessionSnapshot saved;
        CHECK(r.store->try_get_bytes(DriverSessionManager::kSessionKind, "idle", raw));
        CHECK(decode_session_record(st::ByteSpan(raw), saved).is_ok());
        CHECK(saved.durable_live && saved.last_driver_pid == pid);
        r.mgr.reset();
        CHECK(DriverSessionManager::open(*r.store, r.ends, "srv1", "/srv", r.mgr).is_ok());
        CHECK(r.mgr->session("idle")->return_owed == 1);
    }
}

// Grok's compatibility notifications deliver a separate Wake after the last child count.
void test_grok_wakes_only_for_the_fresh_child_after_stop() {
    Rig r;
    r.add("g", "g", Harness::Grok);
    CHECK(r.mgr->start_driver("g").is_ok());
    const auto out = [&](std::string_view line, std::uint64_t now) {
        r.host.enqueue_stdout_all(line);
        CHECK(r.mgr->poll_session("g", 0, now).is_ok());
    };
    const auto snap = [&]() -> const SessionSnapshot& { return *r.mgr->session("g"); };
    out(R"({"jsonrpc":"2.0","id":)" + open_id(r, "session/new") + R"(,"result":{"sessionId":"root"}})", 900);
    const auto done = [&](std::uint64_t now) {
        out(R"({"jsonrpc":"2.0","id":)" + open_id(r, "session/prompt") + R"(,"result":{"stopReason":"end_turn"}})", now);
    };
    CHECK(r.mgr->submit_prompt("g", "first task", nullptr, false, 1000).is_ok());
    out(R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"type":"subagent_started","subagentSessionId":"old"}})", 1100);
    done(1200);
    CHECK(snap().open_turn == 0 && snap().child_count == 1);
    const auto first = r.mgr->driver_pid("g");
    CHECK(r.mgr->blank_slate("g").is_ok());
    CHECK(r.ends.ended.count(first) == 1 && snap().child_count == 0);     // the child went with its driver
    CHECK(r.mgr->end_stop_by_person("g", 1250).is_ok());
    for (std::uint64_t now = 1300; now < 1390; now += 10) CHECK(r.mgr->poll_session("g", 0, now).is_ok());
    CHECK(r.host.spawned_specs().size() == 1 && snap().open_turn == 0 && !snap().wake_pending && snap().queue.empty());

    CHECK(r.mgr->submit_prompt("g", "second task", nullptr, false, 1400).is_ok());
    CHECK(r.written.back().line.find(R"("sessionId":"root")") != std::string::npos);    // the same conversation
    out(R"({"jsonrpc":"2.0","id":)" + open_id(r, "session/load") + R"(,"result":{}})", 1450);
    CHECK(snap().open_turn != 0 && r.host.spawned_specs().size() == 2);
    out(R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"type":"subagent_started","subagentSessionId":"fresh"}})", 1500);
    done(1600);
    CHECK(snap().open_turn == 0 && snap().child_count == 1 && !snap().stopped_children);
    out(R"({"jsonrpc":"2.0","method":"_x.ai/session_notification","params":{"type":"subagent_finished","subagentSessionId":"fresh","summary":"fresh result"}})", 1700);
    CHECK(snap().child_count == 0 && snap().open_turn != 0 && snap().open_turn_is_wake);
    CHECK(r.written.back().line.find("fresh result") != std::string::npos);
    done(1800);
}

// An idle Claude with a background agent, stopped: the driver ends at once and the agent with it, whether or not it would
// take the interrupt (v1 blankSlate: the stop line, then retire). A sibling lifting the stop starts nothing. The next
// prompt says what ended, on a fresh driver, whose own later turns still open.
void test_a_stop_ends_an_idle_claude_with_its_agent(bool refuse_interrupt) {
    Rig r;
    r.add("cl", "cl", Harness::Claude);
    const auto out = [&](std::string_view line, std::uint64_t now) {
        r.host.enqueue_stdout_all(line);
        CHECK(r.mgr->poll_session("cl", 0, now).is_ok());
    };
    const auto snap = [&]() -> const SessionSnapshot& { return *r.mgr->session("cl"); };
    const auto interrupts = [&]() {
        return std::count_if(r.written.begin(), r.written.end(), [](const Written& frame) {
            return frame.line.find(R"("interrupt")") != std::string::npos;
        });
    };
    constexpr auto result = R"({"type":"result","subtype":"success","is_error":false})";
    CHECK(r.mgr->submit_prompt("cl", "start an agent", nullptr, false, 1000).is_ok());
    out(R"({"type":"system","subtype":"task_started","task_id":"bg1","run_id":"r1","task_type":"local_agent","is_backgrounded":true,"description":"audit"})", 1100);
    out(result, 1200);
    CHECK(snap().open_turn == 0 && snap().child_count == 1);
    const auto first = r.mgr->driver_pid("cl");
    if (refuse_interrupt) r.ends.refuse_substring = R"("interrupt")";
    CHECK(r.mgr->blank_slate("cl").is_ok());
    CHECK(interrupts() == (refuse_interrupt ? 0 : 1) && r.ends.ended.count(first) == 1);
    CHECK(snap().child_count == 0 && !snap().driver_alive && !snap().driver_down && snap().return_owed == 0);
    r.ends.refuse_substring.clear();
    CHECK(r.mgr->end_stop_by_person("cl", 1250).is_ok());
    for (std::uint64_t now = 1300; now < 60'000; now += 1000) CHECK(r.mgr->poll_session("cl", 0, now).is_ok());
    CHECK(r.host.spawned_specs().size() == 1 && snap().open_turn == 0 && !snap().wake_pending && snap().queue.empty());

    CHECK(r.mgr->submit_prompt("cl", "the next prompt", nullptr, false, 60'000).is_ok());
    CHECK(r.host.spawned_specs().size() == 2 && r.ends.beside == 0 && snap().open_turn != 0 && !snap().open_turn_is_wake);
    CHECK(r.written.back().line.find("the next prompt") != std::string::npos);
    CHECK(r.written.back().line.find("audit") != std::string::npos);    // told that its agent was ended
    CHECK(r.written.back().line.find("RETURNED") == std::string::npos);
    out(result, 60'100);
    out(R"({"type":"assistant","message":{"id":"independent","content":[{"type":"text","text":"next result"}]}})", 60'200);
    CHECK(snap().open_turn != 0 && snap().open_turn_is_wake && r.ends.ended.size() == 1);
}

// /stop ends the driver at its first idle point, now or once the stopped turn has ended, and with it a timer or a loop its
// harness keeps (v1 supervisor.cpp:1115-1124, 2579-2583). Nothing starts by itself, the prompt written meanwhile is not lost,
// and the person's next one goes on in the same conversation, on a fresh driver.
void test_a_stop_ends_the_driver_once_idle() {
    constexpr auto result = R"({"type":"result","subtype":"success","is_error":false})";
    for (const bool at_work : {false, true}) {
        for (const bool typed_meanwhile : {false, true}) {
            if (typed_meanwhile && !at_work) continue;
            Rig r;
            r.ends.ends_on_close = true;
            r.add("cl", "cl", Harness::Claude);
            const auto snap = [&]() -> const SessionSnapshot& { return *r.mgr->session("cl"); };
            const auto out = [&](std::string_view line, std::uint64_t now) {
                r.host.enqueue_stdout_all(line);
                CHECK(r.mgr->poll_session("cl", 0, now).is_ok());
            };
            CHECK(r.mgr->submit_prompt("cl", "set a loop", nullptr, false, 1000).is_ok());
            out(R"({"type":"system","subtype":"init","session_id":"vend-1"})", 1100);
            if (!at_work) out(result, 1200);
            const auto first = r.mgr->driver_pid("cl");
            CHECK(first > 0 && (snap().open_turn != 0) == at_work);
            CHECK(r.mgr->blank_slate("cl").is_ok());
            if (at_work) {
                CHECK(r.mgr->driver_pid("cl") == first);    // it is told to stop, and is read to the turn's end
                if (typed_meanwhile) CHECK(r.mgr->submit_prompt("cl", "the next prompt", nullptr, false, 1250).is_ok());
                // As the recorded Claude ends a turn that was interrupted (claude-2.1.322-interrupt-agent.jsonl).
                out(R"({"type":"result","subtype":"error_during_execution","is_error":true,"errors":["[ede_diagnostic] result_type=user"]})", 1300);
                CHECK(!snap().last_turn_errored && snap().last_error_message.empty());
            }
            CHECK(r.ends.ended.count(first) == 1);
            for (std::uint64_t now = 2000; now < 9000; now += 500) CHECK(r.mgr->poll_session("cl", 0, now).is_ok());
            CHECK(r.host.spawned_specs().size() == (typed_meanwhile ? 2u : 1u));
            if (!typed_meanwhile) {
                CHECK(!snap().driver_alive && !snap().driver_down && snap().stopped_by_person && snap().return_owed == 0);
                CHECK(r.mgr->submit_prompt("cl", "the next prompt", nullptr, false, 9000).is_ok());
                for (std::uint64_t now = 9100; now < 10000; now += 100) CHECK(r.mgr->poll_session("cl", 0, now).is_ok());
            }
            CHECK(r.host.spawned_specs().size() == 2 && r.ends.beside == 0 && snap().open_turn != 0);
            const auto& argv = r.host.spawned_specs().back().argv;
            const auto at = std::find(argv.begin(), argv.end(), "--resume");
            CHECK(at != argv.end() && at + 1 != argv.end() && *(at + 1) == "vend-1");
            CHECK(std::count_if(r.written.begin(), r.written.end(), [](const Written& frame) {
                      return frame.line.find("the next prompt") != std::string::npos && frame.spawned_then == 2;
                  }) == 1);
        }
    }
}

// An AI that is off, stopped twice: nothing starts, another AI's prompt waits, and the person's next one starts one driver
// and goes first.
void test_a_stop_with_no_driver_starts_nothing() {
    Rig r;
    r.add("ada", "ada");
    for (int stops = 0; stops < 2; ++stops) {
        DriverBlankSlate slate;
        CHECK(r.mgr->blank_slate("ada", &slate).is_ok() && !slate.turn_stopped);
    }
    CHECK(r.mgr->submit_prompt("ada", "another AI's words", nullptr, true, 1000).is_ok());
    for (std::uint64_t now = 1000; now < 200'000; now += 5000) CHECK(r.mgr->poll_session("ada", 0, now).is_ok());
    const auto snap = [&]() -> const SessionSnapshot& { return *r.mgr->session("ada"); };
    CHECK(r.host.spawned_specs().empty() && snap().stopped_by_person && !snap().driver_down && snap().queue.size() == 1);
    CHECK(r.mgr->submit_prompt("ada", "go on", nullptr, false, 200'000).is_ok());
    CHECK(r.host.spawned_specs().size() == 1 && snap().open_turn != 0 && !snap().open_turn_is_peer);
    CHECK(r.written.back().line.find("go on") != std::string::npos && snap().queue.size() == 1);
}

// Stopped while its driver still opens the conversation: that driver ends once it has, and no turn opens on it. What the
// person types meanwhile goes once, on the fresh one, in the same conversation; with nothing typed nothing starts.
void test_a_stop_while_the_driver_starts() {
    for (const bool typed_meanwhile : {false, true}) {
        Rig r;
        r.add("g", "g", Harness::Grok);
        const auto snap = [&]() -> const SessionSnapshot& { return *r.mgr->session("g"); };
        const auto opened = [&](const char* method, const char* result, std::uint64_t now) {
            r.host.enqueue_stdout_all(R"({"jsonrpc":"2.0","id":)" + open_id(r, method) + R"(,"result":)" + result + "}");
            CHECK(r.mgr->poll_session("g", 0, now).is_ok());
        };
        CHECK(r.mgr->submit_prompt("g", "dropped by the stop", nullptr, false, 1000).is_ok());
        const auto first = r.mgr->driver_pid("g");
        CHECK(first > 0 && snap().open_turn == 0 && snap().queue.size() == 1);
        CHECK(r.mgr->blank_slate("g").is_ok() && r.mgr->blank_slate("g").is_ok());
        CHECK(snap().queue.empty() && r.ends.ended.empty());
        if (typed_meanwhile) CHECK(r.mgr->submit_prompt("g", "the next prompt", nullptr, false, 1100).is_ok());
        opened("session/new", R"({"sessionId":"root"})", 1200);
        for (std::uint64_t now = 1300; now < 2000; now += 100) CHECK(r.mgr->poll_session("g", 0, now).is_ok());
        CHECK(r.ends.ended.count(first) == 1 && r.ends.beside == 0);
        CHECK(r.host.spawned_specs().size() == (typed_meanwhile ? 2u : 1u));
        if (!typed_meanwhile) {
            CHECK(snap().stopped_by_person && !snap().driver_alive && !snap().driver_down && !snap().last_turn_errored);
            CHECK(r.mgr->submit_prompt("g", "the next prompt", nullptr, false, 2000).is_ok());
        }
        opened("session/load", "{}", 2100);
        CHECK(r.host.spawned_specs().size() == 2 && snap().open_turn != 0 && snap().queue.empty());
        const auto written = [&](std::string_view text) {
            return std::count_if(r.written.begin(), r.written.end(),
                                 [&](const Written& w) { return w.line.find(text) != std::string::npos; });
        };
        CHECK(written("the next prompt") == 1 && written("dropped by the stop") == 0);
    }
}

// Two stops at work are one: the harness is told, the driver ends with the turn, once.
void test_two_stops_end_one_driver() {
    Rig r;
    r.add("ada", "ada");
    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("ada", "work", &turn, false, 1000).is_ok());
    const auto first = r.mgr->driver_pid("ada");
    CHECK(r.mgr->blank_slate("ada").is_ok() && r.mgr->blank_slate("ada").is_ok());
    CHECK(r.mgr->driver_pid("ada") == first && r.ends.ended.empty());
    proto::Done done;
    done.turn = turn;
    done.outcome = proto::Outcome::Stopped;
    r.host.enqueue_stdout_all(proto::encode_driver_message(done));
    CHECK(r.mgr->poll_session("ada", 0, 1100).is_ok());
    CHECK(r.ends.ended.size() == 1 && r.ends.ended.count(first) == 1 && r.mgr->session("ada")->driver_ends == 1);
    CHECK(r.mgr->blank_slate("ada").is_ok());
    for (std::uint64_t now = 1200; now < 100'000; now += 1000) CHECK(r.mgr->poll_session("ada", 0, now).is_ok());
    const auto* snap = r.mgr->session("ada");
    CHECK(r.host.spawned_specs().size() == 1 && snap->driver_ends == 1 && snap->last_end == kEndedAfterStop);
    CHECK(snap->stopped_by_person && !snap->driver_alive && !snap->driver_down && !snap->last_turn_errored);
}

// A prompt that comes while the stopped driver still ends waits for its end, and shortens none of its time: it may be
// writing the conversation the prompt goes on in (v1 Supervisor::endQuietly, 2 s, then SIGTERM, 2 s, then SIGKILL). It then
// goes once, on one fresh driver, started with the model and effort the session has.
void test_a_prompt_waits_for_the_stopped_driver_to_end() {
    for (const bool deaf : {false, true}) {
        Rig r;
        r.add("cl", "cl", Harness::Claude);
        SessionConfig chosen = r.mgr->session("cl")->config;
        chosen.model = "model-b";
        chosen.effort = "high";
        CHECK(r.mgr->create_or_update_session(chosen).is_ok());
        r.ends.ends_on_close = false;
        r.ends.ignore_term = deaf;
        const auto snap = [&]() -> const SessionSnapshot& { return *r.mgr->session("cl"); };
        CHECK(r.mgr->submit_prompt("cl", "work", nullptr, false, 1000).is_ok());
        r.host.enqueue_stdout_all(R"({"type":"system","subtype":"init","session_id":"vend-1"})");
        r.host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false})");
        CHECK(r.mgr->poll_session("cl", 0, 2000).is_ok());
        CHECK(r.mgr->blank_slate("cl").is_ok());
        CHECK(r.mgr->submit_prompt("cl", "another AI's words", nullptr, true, 2001).is_ok());
        CHECK(r.mgr->submit_prompt("cl", "the next prompt", nullptr, false, 2002).is_ok());
        CHECK(!snap().stopped_by_person && snap().open_turn == 0 && snap().queue.size() == 2 && r.mgr->driver_not_ready("cl"));
        const std::uint64_t gone = deaf ? 6000 : 4000;
        for (std::uint64_t now = 2100; now < gone; now += 100) CHECK(r.mgr->poll_session("cl", 0, now).is_ok());
        CHECK(r.ends.kills == 0 && r.ends.terms == (deaf ? 1 : 0) && r.host.spawned_specs().size() == 1);
        for (std::uint64_t now = gone; now < gone + 500; now += 100) CHECK(r.mgr->poll_session("cl", 0, now).is_ok());
        CHECK(r.ends.kills == (deaf ? 1 : 0) && r.ends.terms == 1 && r.ends.beside == 0);
        CHECK(r.host.spawned_specs().size() == 2 && snap().open_turn != 0 && !snap().open_turn_is_peer);
        CHECK(snap().queue.size() == 1 && snap().queue.front().is_peer);
        CHECK(std::count_if(r.written.begin(), r.written.end(), [](const Written& w) {
                  return w.line.find("the next prompt") != std::string::npos;
              }) == 1);
        const auto& before = r.host.spawned_specs().front().argv;
        const auto& argv = r.host.spawned_specs().back().argv;
        const auto after = [](const std::vector<std::string>& args, std::string_view flag) {
            const auto at = std::find(args.begin(), args.end(), flag);
            return at == args.end() || at + 1 == args.end() ? std::string() : *(at + 1);
        };
        CHECK(after(argv, "--resume") == "vend-1" && after(before, "--resume").empty());
        CHECK(after(argv, "--model") == "model-b" && std::count(argv.begin(), argv.end(), "--effort=high") == 1);
    }
}

// One that outlives its SIGKILL, refused or slow to take effect, still holds the conversation: no second driver is started
// beside it, however long that lasts. The kill is tried again, spaced; the prompt waits and goes once, when it has ended.
void test_no_driver_starts_beside_one_that_outlives_its_kill() {
    for (const bool refused : {true, false}) {
        Rig r;
        r.add("cl", "cl", Harness::Claude);
        r.ends.ends_on_close = false;
        r.ends.ignore_term = true;
        r.ends.refuse_force = refused;
        r.ends.delay_force_exit = !refused;
        const auto snap = [&]() -> const SessionSnapshot& { return *r.mgr->session("cl"); };
        const auto poll = [&](std::uint64_t now) { CHECK(r.mgr->poll_session("cl", 0, now).is_ok()); };
        const auto written = [&] {
            return std::count_if(r.written.begin(), r.written.end(),
                                 [](const Written& w) { return w.line.find("the next prompt") != std::string::npos; });
        };
        CHECK(r.mgr->submit_prompt("cl", "work", nullptr, false, 1000).is_ok());
        r.host.enqueue_stdout_all(R"({"type":"system","subtype":"init","session_id":"vend-1"})");
        r.host.enqueue_stdout_all(R"({"type":"result","subtype":"success","is_error":false})");
        poll(2000);
        CHECK(r.mgr->blank_slate("cl").is_ok());
        CHECK(r.mgr->submit_prompt("cl", "the next prompt", nullptr, false, 2001).is_ok());
        for (std::uint64_t now = 2100; now <= 6000; now += 100) poll(now);
        CHECK(r.ends.terms == 1 && r.ends.kills == 1 && r.host.spawned_specs().size() == 1);
        if (refused) {
            // Past the wait of a start for the old driver (45 s) too.
            for (std::uint64_t now = 6100; now <= 70'000; now += 100) {
                poll(now);
                CHECK(r.host.spawned_specs().size() == 1 && r.ends.beside == 0 && written() == 0);
            }
            CHECK(r.ends.kills == 33);      // each 2 s, not at each poll
            CHECK(snap().queue.size() == 1 && snap().queue.front().text == "the next prompt" && r.mgr->driver_pid("cl") == -1);
            r.ends.refuse_force = false;
        } else {
            poll(6100);     // killed, and not gone yet
            CHECK(r.host.spawned_specs().size() == 1 && written() == 0);
        }
        for (std::uint64_t now = 70'100; now < 73'000; now += 100) poll(now);
        CHECK(r.ends.kills == (refused ? 34 : 1) && r.ends.running.size() == 1 && r.ends.beside == 0);
        CHECK(r.host.spawned_specs().size() == 2 && snap().open_turn != 0 && snap().queue.empty() && written() == 1);
        CHECK(!snap().last_turn_errored && snap().driver_alive);
    }
    // The server's own stop does not wait for it: its bound is the grace.
    Rig r;
    r.add("ada", "ada");
    CHECK(r.mgr->start_driver("ada").is_ok());
    CHECK(r.mgr->poll_session("ada", 0, 1000).is_ok());
    r.ends.ends_on_close = false;
    r.ends.ignore_term = true;
    r.ends.refuse_force = true;
    CHECK(r.mgr->blank_slate("ada").is_ok());
    for (std::uint64_t now = 1100; now < 8000; now += 100) CHECK(r.mgr->poll_session("ada", 0, now).is_ok());
    std::uint64_t now = 50'000;
    r.mgr->end_drivers([&] { return now; }, [&](int ms) {
        now += static_cast<std::uint64_t>(ms);
        CHECK(now < 60'000);
    });
    CHECK(now <= 54'050);
}

// The task a fresh driver runs is its own, though it has the name of the one the stop ended.
void test_claude_replaces_a_cancelled_task(bool restart) {
    Rig r;
    r.add("cl", "cl", Harness::Claude);
    const auto out = [&](std::string_view line, std::uint64_t now) {
        r.host.enqueue_stdout_all(line);
        CHECK(r.mgr->poll_session("cl", 0, now).is_ok());
    };
    const auto snap = [&]() -> const SessionSnapshot& { return *r.mgr->session("cl"); };
    constexpr auto result = R"({"type":"result","subtype":"success","is_error":false})";
    CHECK(r.mgr->submit_prompt("cl", "first task", nullptr, false, 1000).is_ok());
    out(R"({"type":"system","subtype":"task_started","task_id":"bg1","run_id":"r1","task_type":"local_agent","is_backgrounded":true,"description":"audit"})", 1100);
    out(result, 1200);
    CHECK(r.mgr->blank_slate("cl").is_ok());
    CHECK(r.mgr->end_stop_by_person("cl", 1250).is_ok());
    CHECK(r.mgr->submit_prompt("cl", "second task", nullptr, false, 1300).is_ok());
    CHECK(snap().child_count == 0 && r.host.spawned_specs().size() == 2);
    out(R"({"type":"system","subtype":"background_tasks_changed","tasks":[{"task_id":"bg2","run_id":"r2","task_type":"local_agent","description":"audit"}]})", 1400);
    CHECK(snap().child_count == 1 && !snap().stopped_children);
    out(result, 1500);
    CHECK(snap().open_turn == 0 && snap().child_count == 1);
    if (restart) {
        r.mgr.reset();
        CHECK(DriverSessionManager::open(*r.store, r.ends, "srv1", "/srv", r.mgr).is_ok());
        CHECK(snap().queue.size() == 1 && snap().queue.front().is_wake);
        return;
    }
    out(R"({"type":"system","subtype":"task_notification","task_id":"bg2","run_id":"r2","status":"completed","summary":"fresh"})", 1600);
    out(R"({"type":"assistant","message":{"id":"own","content":[{"type":"text","text":"fresh result"}]}})", 1700);
    CHECK(snap().child_count == 0 && snap().open_turn != 0 && snap().open_turn_is_wake);
    out(result, 1800);
}

void test_a_persons_stop_survives_ordered_server_stop() {
    constexpr auto result = R"({"type":"result","subtype":"success","is_error":false})";
    constexpr auto person_steer = "discard-this-person-steer";
    constexpr auto peer_steer = "hold-this-peer-steer";
    for (const bool result_buffered : {false, true}) {
        Rig r;
        r.add("cl", "cl", Harness::Claude);
        const auto out = [&](std::string_view line, std::uint64_t now) {
            r.host.enqueue_stdout_all(line);
            CHECK(r.mgr->poll_session("cl", 0, now).is_ok());
        };
        const auto snap = [&]() -> const SessionSnapshot& { return *r.mgr->session("cl"); };
        const auto times_written = [&](std::string_view text) {
            return std::count_if(r.written.begin(), r.written.end(),
                                 [&](const Written& frame) { return frame.line.find(text) != std::string::npos; });
        };

        CHECK(r.mgr->submit_prompt("cl", "start an agent", nullptr, false, 1000).is_ok());
        out(R"({"type":"system","subtype":"task_started","task_id":"bg1","run_id":"r1","task_type":"local_agent","is_backgrounded":true,"description":"audit"})",
            1100);
        out(result, 1200);
        CHECK(snap().open_turn == 0 && snap().child_count == 1);
        // Throttled, so that the turn Claude then begins by itself is held.
        CHECK(r.mgr->submit_prompt("cl", "throttled", nullptr, false, 1210).is_ok());
        out(R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected","rateLimitType":"overage_window","resetsAt":2}})", 1220);
        out(R"({"type":"result","subtype":"error_during_execution","is_error":true,"result":"rate limited"})", 1230);
        out(R"({"type":"system","subtype":"task_notification","task_id":"bg1","run_id":"r1","status":"completed","summary":"found two"})",
            1300);
        out(R"({"type":"assistant","message":{"id":"own","content":[{"type":"text","text":"agent result"}]}})", 1400);
        CHECK(snap().open_turn == 0 && !snap().held_wake.empty());

        // The prompt and both steers wait behind Claude's own turn.
        CHECK(r.mgr->submit_prompt("cl", "prompt crossing the own turn", nullptr, false, 1500).is_ok());
        CHECK(r.mgr->steer_open_turn("cl", person_steer, true, nullptr, 1510).is_ok());
        CHECK(r.mgr->steer_open_turn("cl", peer_steer, false, nullptr, 1520).is_ok());
        CHECK(snap().open_turn != 0 && snap().pending_steers.size() == 2);
        CHECK(times_written(person_steer) == 0 && times_written(peer_steer) == 0);

        DriverBlankSlate stop;
        CHECK(r.mgr->blank_slate("cl", &stop).is_ok());
        CHECK(stop.turn_stopped && stop.steers_dropped == 1 && stop.peer_prompts_kept == 1);
        CHECK(snap().stopped_by_person && snap().pending_steers.empty());
        if (result_buffered) {
            r.host.enqueue_stdout_all(R"({"type":"result","subtype":"error_during_execution","is_error":true,"errors":["interrupted"]})");
        }
        r.ends.ends_on_close = true;
        std::uint64_t clock = 2000;
        r.mgr->end_drivers([&] { return clock; }, [&](int ms) { clock += static_cast<std::uint64_t>(ms); });
        CHECK(r.ends.running.empty());
        r.mgr->shutdown();
        r.mgr.reset();

        CHECK(DriverSessionManager::open(*r.store, r.ends, "srv1", "/srv", r.mgr).is_ok());
        r.mgr->set_wall_wrapper(pass_through_wall);
        r.mgr->set_admin_authority([](const std::string&) { return true; });
        CHECK(snap().stopped_by_person && snap().open_turn == 0);
        CHECK(snap().queue.size() == 1 && snap().queue.front().is_peer && snap().queue.front().text == peer_steer);
        CHECK(r.mgr->poll_session("cl", 0, 2100).is_ok());
        CHECK(r.mgr->poll_session("cl", 0, 2200).is_ok());
        CHECK(r.host.spawned_specs().size() == 1 && times_written(peer_steer) == 0);

        CHECK(r.mgr->submit_prompt("cl", "fresh person prompt", nullptr, false, 2300).is_ok());
        CHECK(r.written.back().line.find("fresh person prompt") != std::string::npos);
        CHECK(times_written(peer_steer) == 0);
        out(result, 2400);
        CHECK(snap().open_turn_is_peer && snap().queue.empty());
        CHECK(times_written(peer_steer) == 1 && times_written(person_steer) == 0);
    }
    std::printf("  PASS test_a_persons_stop_survives_ordered_server_stop\n");
}

int main() {
    test_an_admins_restart_gives_untaken_mail_again();
    test_an_admin_never_passes_a_sign_in();
    test_the_servers_stop_gives_each_driver_its_time();
    test_server_stop_records_accepted_force_stop();
    test_refused_force_preserves_live_driver_on_both_shutdown_paths();
    test_grok_wakes_only_for_the_fresh_child_after_stop();
    test_a_stop_ends_an_idle_claude_with_its_agent(false);
    test_a_stop_ends_an_idle_claude_with_its_agent(true);
    test_claude_replaces_a_cancelled_task(false);
    test_claude_replaces_a_cancelled_task(true);
    test_a_stop_ends_the_driver_once_idle();
    test_a_stop_with_no_driver_starts_nothing();
    test_a_stop_while_the_driver_starts();
    test_two_stops_end_one_driver();
    test_a_prompt_waits_for_the_stopped_driver_to_end();
    test_no_driver_starts_beside_one_that_outlives_its_kill();
    test_a_persons_stop_survives_ordered_server_stop();
    test_an_empty_enter_ends_a_pending_restart();
    test_clear_during_restart_cannot_report_both_tabs_ready();
    test_restart_queues_person_prompt_for_replacement();
    test_restart_stops_then_starts_only_its_ai();
    test_restart_is_never_refused();
    test_restart_keeps_the_conversation();
    test_person_restart_lifts_a_sign_in_hold();
    test_restart_reports_a_failed_start();
    test_a_restart_with_no_login_asks_for_one();
    test_partial_start_leaves_every_session_stopped();
    test_drain_error_is_not_a_failed_start();
    test_restart_with_words_after_restarts_nothing();
    test_restart_reaches_every_session_of_the_ai();
    test_fresh_driver_that_exits_is_not_ready();
    test_restart_skips_a_closed_tab();
    test_the_person_goes_on_while_it_starts();
    test_seen_then_gone_fails_the_restart();
    test_a_silent_fresh_driver_fails_the_restart();
    test_a_driver_that_will_not_take_the_stop_is_ended();
    test_the_fresh_driver_waits_for_the_old_one_to_go();
    test_refused_force_stop_keeps_the_replacement_waiting();
    test_restart_of_the_harnesses_that_open_a_session();
    test_a_claude_that_refuses_initialize_is_not_ready();
    test_a_restart_waits_for_what_its_starts_need();
    test_a_refused_need_fails_the_whole_restart();
    test_a_prompt_waits_with_its_start();
    test_a_refusal_ends_the_start_the_other_tab_is_owed();
    test_a_start_refused_at_once_is_tried_once();
    test_a_queue_refused_after_an_exit_says_so();
    test_a_closed_tab_waits_for_nothing();
    test_one_commit_for_many_sessions();
    std::printf("app_drivers_restart: %d checks passed\n", g_checks);
    return 0;
}
