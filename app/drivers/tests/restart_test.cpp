// /restart of one AI on the server (app/drivers/restart.cpp; v1 #2018): the stop path, then a fresh driver on the same
// vendor session; never refused; a sign-in hold stands; only that AI. Mock processes only: no real time, sockets or
// network. Linked against nexus_app_drivers as shipped (not the Mock-for-anyone test variant).
#include "sessions.h"

#include <cstdio>
#include <cstdlib>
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
        std::unique_ptr<ProcessHandle> h;
        Status s = inner_.spawn(spec, preserve_fds, h);
        if (s.is_ok()) out = std::make_unique<Handle>(std::move(h), ended);
        return s;
    }
    std::set<std::int64_t> ended;

private:
    class Handle final : public ProcessHandle {
    public:
        Handle(std::unique_ptr<ProcessHandle> h, std::set<std::int64_t>& ended) : h_(std::move(h)), ended_(ended) {}
        Status write_line(std::string_view line) override { return h_->write_line(line); }
        Status close_stdin() override { return h_->close_stdin(); }
        Status read_lines(int t, std::vector<std::string>& l, bool& eof) override { return h_->read_lines(t, l, eof); }
        ProcessExit poll_exit() override { return h_->poll_exit(); }
        Status terminate(bool force) override {
            ended_.insert(h_->pid());
            return h_->terminate(force);
        }
        std::int64_t pid() const override { return h_->pid(); }

    private:
        std::unique_ptr<ProcessHandle> h_;
        std::set<std::int64_t>& ended_;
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
    CHECK(r.mgr->submit_prompt("ada", "ada's queued").is_ok());
    CHECK(r.mgr->session("ada")->open_turn != 0);
    CHECK(r.mgr->session("bo")->open_turn != 0);
    const std::int64_t ada_old = r.mgr->driver_pid("ada");
    const std::int64_t bo_old = r.mgr->driver_pid("bo");
    const std::uint64_t bo_turn = r.mgr->session("bo")->open_turn;
    const std::uint32_t ada_owed = r.mgr->session("ada")->return_owed;

    std::string notice;
    CHECK(r.mgr->submit_user_command("ada", "  /restart ", &notice).is_ok());

    // The stop path ran on ada's old driver (its queue dropped, as /stop drops it); bo was sent no stop. ada's turn
    // is open, so its driver ends at that turn's end or the stop's deadline: here the driver never ends it.
    CHECK(r.stop_written_while(2));
    CHECK(r.stops_written() == 1);
    CHECK(r.mgr->session("ada")->queue.empty());
    CHECK(r.host.spawned_specs().size() == 2);
    CHECK(notice == "Restarting ada's driver: waiting for open turns to stop before starting replacements "
                    "on the drivers file and its launcher's files as they are now, resuming this conversation. "
                    "As /stop does, this clears queued person prompts and self-wakes. Peer mail stays held.");
    CHECK(r.mgr->poll_session("ada", 0, 1000).is_ok());
    CHECK(r.host.spawned_specs().size() == 2);
    CHECK(r.mgr->poll_session("ada", 0, 10999).is_ok());
    CHECK(r.host.spawned_specs().size() == 2);
    CHECK(r.mgr->poll_session("ada", 0, 11000).is_ok());
    bool cut = false;
    for (const auto& t : r.mgr->session("ada")->transcript)
        cut = cut || t.text == "This turn was ended by the restart: its driver did not stop it within 10 s.";
    CHECK(cut);
    // A fresh driver for ada, ready: alive, not down, no turn open, nothing owed for a cut the person asked for.
    CHECK(r.host.spawned_specs().size() == 3);
    const SessionSnapshot* ada = r.mgr->session("ada");
    CHECK(ada->driver_alive);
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
    CHECK(r.mgr->restart_driver("ada", true, 1000, &answer).is_ok());
    CHECK(answer.find("Peer mail stays held.") != std::string::npos);
    CHECK(r.mgr->session("ada")->queue.size() == 1);
    CHECK(r.mgr->submit_prompt("ada", "replacement prompt").is_ok());
    proto::Error error;
    error.cause = "Not signed in";
    error.code = proto::ErrorCode::NoCredential;
    error.turn = outgoing;
    r.host.enqueue_stdout_all(proto::encode_driver_message(error));
    CHECK(r.mgr->poll_session("ada", 0, 1500).is_ok());
    CHECK(r.host.spawned_specs().size() == 2);
    CHECK(!r.mgr->session("ada")->sign_in_held);
    CHECK(r.mgr->session("ada")->open_turn > outgoing);
    bool sent = false;
    for (const auto& write : r.written) {
        CHECK(write.line.find("held mail") == std::string::npos);
        if (write.line.find("replacement prompt") == std::string::npos) continue;
        CHECK(write.spawned_then == 2);
        CHECK(!sent);
        sent = true;
    }
    CHECK(sent);
}

// Never refused: a restart with no driver ever started, and one with the driver down after a crash, both start one.
void test_restart_is_never_refused() {
    Rig r;
    r.add("cold", "cold");
    CHECK(r.mgr->restart_driver("cold", true, 1000).is_ok());
    CHECK(r.host.spawned_specs().size() == 1);
    CHECK(r.mgr->session("cold")->driver_alive);

    CHECK(r.mgr->submit_prompt("cold", "a turn the crash cuts").is_ok());
    CHECK(r.mgr->handle_driver_crash("cold", "killed").is_ok());
    CHECK(r.mgr->session("cold")->driver_down);
    CHECK(!r.mgr->session("cold")->driver_alive);
    CHECK(r.mgr->restart_driver("cold", true, 2000).is_ok());
    CHECK(r.host.spawned_specs().size() == 2);
    CHECK(r.mgr->session("cold")->driver_alive);
    CHECK(!r.mgr->session("cold")->driver_down);

    // Twice in a row is two restarts, not one refused.
    CHECK(r.mgr->restart_driver("cold", true, 3000).is_ok());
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

    CHECK(r.mgr->restart_driver("cl", true, 2000).is_ok());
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

// The person's own restart lifts a sign-in hold and starts a driver; another's (restart-ai) keeps it and starts none.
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
        CHECK(r.mgr->submit_user_command("si", "/restart", &notice).is_ok());
        CHECK(r.host.spawned_specs().size() == 2);
        CHECK(r.mgr->session("si")->driver_alive);
        CHECK(!r.mgr->session("si")->sign_in_held);
        CHECK(notice.rfind("Restarting si's driver: it ", 0) == 0);
    }
    {
        Rig r;
        sign_in_held(r, "sa");
        std::string answer;
        CHECK(r.mgr->restart_driver("sa", /*person=*/false, 2000, &answer).is_ok());
        CHECK(r.host.spawned_specs().size() == 1);
        CHECK(!r.mgr->session("sa")->driver_alive);
        CHECK(r.mgr->session("sa")->sign_in_held);
        CHECK(answer.find("the start failed: its harness needs a sign-in") != std::string::npos);
    }
    std::printf("  PASS test_person_restart_lifts_a_sign_in_hold\n");
}

// A start that fails is said in the answer (the command itself never fails), after the stop: here a non-admin Claude driver with no
// wall set, which start_driver refuses before anything is spawned.
void test_restart_reports_a_failed_start() {
    Rig r(/*with_wall=*/false);
    r.add("nw", "nw", Harness::Claude);
    std::string notice;
    CHECK(r.mgr->submit_user_command("nw", "/restart", &notice).is_ok());
    CHECK(r.host.spawned_specs().empty());
    CHECK(notice.rfind("Restarting nw's driver: the start failed: ", 0) == 0);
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
    CHECK(notice == "Use /restart on its own to restart this AI's driver, or /restart window to restart this window.");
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
    CHECK(r.mgr->submit_user_command("a1", "/restart", &notice).is_ok());
    CHECK(r.host.spawned_specs().size() == 5);
    CHECK(r.mgr->driver_pid("b1") == bo);
    CHECK(notice == "Restarting ada's 2 drivers: it ends now and starts again on the drivers file and its launcher's "
                    "files as they are now, resuming this conversation. As /stop does, this clears queued person "
                    "prompts and self-wakes. Peer mail stays held.");
    CHECK(r.mgr->session("a1")->child_count == 0);
    CHECK(r.mgr->session("a1")->return_owed == 1);
    CHECK(r.mgr->session("a1")->last_return_notice.rfind("nexus: notice ended-work-", 0) == 0);
    CHECK(r.mgr->session("a1")->last_return_notice.find("- sub-agent or task \"bench\" of your harness: nexus ended its driver at ") != std::string::npos);
    CHECK(r.mgr->session("a2")->return_owed == 0);
    CHECK(r.stops_written() == 1);
    CHECK(r.stop_written_while(3));
    for (const auto& write : r.written) {
        if (write.line.find("\"stop\"") == std::string::npos) continue;
        proto::ServerMessage msg;
        CHECK(proto::decode_server_message(write.line, msg).is_ok());
        const auto* stop = std::get_if<proto::Stop>(&msg);
        CHECK(stop && stop->turn == previous_turn);
    }
    CHECK(r.mgr->session("a1")->last_return_notice.find("2 unnamed sub-agents or tasks") != std::string::npos);

    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("a1", "first replacement prompt", &turn).is_ok());
    CHECK(r.written.back().spawned_then == 5);
    CHECK(r.written.back().line.find("notice ended-work-") != std::string::npos);
    CHECK(r.written.back().line.find("first replacement prompt") != std::string::npos);
    proto::Done done;
    done.turn = turn;
    done.outcome = proto::Outcome::Stopped;
    r.host.enqueue_stdout_all(proto::encode_driver_message(done));
    CHECK(r.mgr->poll_session("a1", 0, 2000).is_ok());
    CHECK(r.mgr->session("a1")->return_owed == 1);

    CHECK(r.mgr->submit_prompt("a1", "second replacement prompt", &turn).is_ok());
    CHECK(r.written.back().line.find("possibly repeated") != std::string::npos);
    done.turn = turn;
    done.outcome = proto::Outcome::Ok;
    r.host.enqueue_stdout_all(proto::encode_driver_message(done));
    CHECK(r.mgr->poll_session("a1", 0, 3000).is_ok());
    CHECK(r.mgr->session("a1")->return_owed == 0);
    CHECK(r.mgr->submit_prompt("a1", "third replacement prompt").is_ok());
    CHECK(r.written.back().line.find("notice ended-work-") == std::string::npos);
    CHECK(r.mgr->submit_prompt("a2", "sibling replacement prompt").is_ok());
    CHECK(r.written.back().line.find("notice ended-work-") == std::string::npos);
    std::printf("  PASS test_restart_reaches_every_session_of_the_ai\n");
}

// A notice of ended work no turn has confirmed: the engine killed with an idle driver, then the driver that exits in the turn
// that carries it. Each time it goes again, once, with the newest RETURNED behind it; an answered turn ends both.
void test_an_unconfirmed_notice_of_ended_work_goes_again() {
    Rig r;
    r.add("a1", "ada");
    r.mgr.reset();
    const std::string kind(DriverSessionManager::kSessionKind);
    st::Record rec;
    SessionSnapshot s;
    CHECK(r.store->get_into(kind, "a1", rec));
    CHECK(decode_session_record(st::ByteSpan(rec.value), s).is_ok());
    s.return_owed = 1;
    s.last_return_notice = "nexus: notice ended-work-7, made up:\n- sleep (pid 42)";
    s.durable_live = true;
    CHECK(r.store->transact([&](st::Transaction& tx) { return tx.put(kind, "a1", encode_session_record(s), rec.schema); }).is_ok());
    CHECK(DriverSessionManager::open(*r.store, r.ends, "srv1", "/srv", r.mgr).is_ok());
    r.mgr->set_wall_wrapper(pass_through_wall);
    r.mgr->set_admin_authority([](const std::string&) { return true; });
    CHECK(r.mgr->session("a1")->last_return_notice.rfind(s.last_return_notice + "]\n\n[RETURNED: nexus-server restarted", 0) == 0);

    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("a1", "first", &turn).is_ok());
    r.host.exit_all(1);
    CHECK(r.mgr->poll_session("a1", 0, 1000).is_ok());
    CHECK(r.mgr->session("a1")->last_return_notice == s.last_return_notice +
                                                          "]\n\n[RETURNED: driver exited while turn/background work was open.");
    CHECK(r.mgr->submit_prompt("a1", "second", &turn).is_ok());
    CHECK(r.written.back().line.find("notice ended-work-7, ") != std::string::npos);
    proto::Done done;
    done.turn = turn;
    done.outcome = proto::Outcome::Ok;
    r.host.enqueue_stdout_all(proto::encode_driver_message(done));
    CHECK(r.mgr->poll_session("a1", 0, 2000).is_ok());
    CHECK(r.mgr->session("a1")->return_owed == 0 && r.mgr->session("a1")->last_return_notice.empty());
    std::printf("  PASS test_an_unconfirmed_notice_of_ended_work_goes_again\n");
}

} // namespace

int main() {
    test_an_unconfirmed_notice_of_ended_work_goes_again();
    test_restart_queues_person_prompt_for_replacement();
    test_restart_stops_then_starts_only_its_ai();
    test_restart_is_never_refused();
    test_restart_keeps_the_conversation();
    test_person_restart_lifts_a_sign_in_hold();
    test_restart_reports_a_failed_start();
    test_restart_with_words_after_restarts_nothing();
    test_restart_reaches_every_session_of_the_ai();
    std::printf("app_drivers_restart: %d checks passed\n", g_checks);
    return 0;
}
