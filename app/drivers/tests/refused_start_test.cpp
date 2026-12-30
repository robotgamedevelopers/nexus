// What the person wrote is never lost because no driver would start: whatever refuses the start (here a login that is not
// there, a wall that says no and a program that will not run), the prompt is kept at the front of the queue, shown with
// why, stored, and sent, once and in order, when a driver starts. No sign-in, no window: this holds by itself.
// Mock processes only: no real time, sockets or network.
#include "sessions.h"

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

#define CHECK(x)                                                                            \
    do {                                                                                    \
        if (!(x)) {                                                                         \
            std::fprintf(stderr, "CHECK FAILED at %s:%d: %s\n", __FILE__, __LINE__, #x);     \
            std::abort();                                                                   \
        }                                                                                   \
    } while (0)

// A process that has ended already: nothing can be written to it.
class Gone final : public ProcessHandle {
public:
    Status write_line(std::string_view) override { return Status::failed("write: Broken pipe"); }
    Status close_stdin() override { return Status::ok(); }
    Status read_lines(int, std::vector<std::string>&, bool& eof) override {
        eof = true;
        return Status::ok();
    }
    ProcessExit poll_exit() override {
        ProcessExit ex;
        ex.exited = true;
        ex.status = 1;
        return ex;
    }
    Status terminate(bool) override { return Status::ok(); }
    std::int64_t pid() const override { return 4242; }
};

// The mock host, which refuses every spawn while `refuses` says why.
class Host final : public ProcessHost {
public:
    Status spawn(const HarnessLaunchSpec& spec, const std::vector<int>& fds, std::unique_ptr<ProcessHandle>& out) override {
        if (at_try) at_try();
        if (!refuses.empty()) return Status::failed(refuses);
        if (at_spawn) at_spawn();
        ++spawned;
        if (ends_at_once) {
            out = std::make_unique<Gone>();
            return Status::ok();
        }
        return inner.spawn(spec, fds, out);
    }
    std::string refuses;
    std::function<void()> at_spawn;
    std::function<void()> at_try;
    int spawned = 0;
    bool ends_at_once = false;
    std::vector<std::string> written;
    MockProcessHost inner{[this](std::string_view line) {
        written.emplace_back(line);
        return std::vector<std::string>{};
    }};
};

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    Host host;
    std::string wall_refuses;
    bool admin = false;
    std::string login_refuses;
    std::unique_ptr<DriverSessionManager> mgr;

    Rig() {
        CHECK(st::Store::open(mem, "refused-start", st::OpenOptions{}, store).is_ok());
        open();
    }
    void open() {
        CHECK(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        mgr->set_admin_authority([this](const std::string&) { return admin; });
        mgr->set_driver_log([](std::string_view) {});
        mgr->set_wall_wrapper([this](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                     std::vector<int>&) {
            if (!wall_refuses.empty()) return Status::refused(wall_refuses);
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        mgr->set_claude_token_source([this](const SessionConfig&, int&) {
            return login_refuses.empty() ? Status::ok() : Status::refused(login_refuses);
        });
    }
    void reopen() {
        mgr->shutdown();
        mgr.reset();
        open();
    }
    void add(Harness h = Harness::Claude) {
        SessionConfig cfg;
        cfg.session_id = "1";
        cfg.ai_name = "ada";
        cfg.account = "acct-a";
        cfg.harness = h;
        cfg.binary = "/bin/driver";
        cfg.project_dir = "/srv/project";
        cfg.include_project_tools = false;
        CHECK(mgr->create_or_update_session(cfg).is_ok());
    }
    const SessionSnapshot& s() const { return *mgr->session("1"); }
    Status say(const char* text, bool peer = false) {
        turn = 99;
        return mgr->submit_prompt("1", text, &turn, peer, ++now);
    }
    // The prompts any driver was given, in order.
    std::string sent() const {
        std::string out;
        for (const std::string& l : host.written) {
            for (const char* p : {"first words", "second words", "third words"}) {
                if (l.find(p) != std::string::npos) out += std::string(out.empty() ? "" : ",") + std::string(p, 5);
            }
        }
        return out;
    }
    bool said(const std::string& words) const {
        for (const auto& t : s().transcript) {
            if (t.kind == SessionSnapshot::TranscriptItem::Kind::Notice && t.text.find(words) != std::string::npos) return true;
        }
        return false;
    }
    std::uint64_t now = 1000;
    std::uint64_t turn = 0;
};

void kept_whatever_refuses() {
    const std::vector<std::pair<std::string, std::function<std::string&(Rig&)>>> refusals{
        {"no-credential: the account acct-a is not logged in", [](Rig& r) -> std::string& { return r.login_refuses; }},
        {"wall refused: a directory", [](Rig& r) -> std::string& { return r.wall_refuses; }}};
    for (const auto& [why, set] : refusals) {
        Rig r;
        r.add();
        set(r) = why;
        CHECK(r.say("first words").is_ok() && r.turn == 0);
        CHECK(r.s().queue.size() == 1 && r.s().queue[0].text == "first words" && !r.s().queue[0].is_peer);
        CHECK(r.s().open_turn == 0 && r.s().next_turn == 1 && r.sent().empty());
        CHECK(r.said(why) && r.s().last_turn_errored && r.s().last_error_code == "driver_start");
        // A second one waits behind the first, and says why again.
        const auto notices = [&r, why = why] {
            std::size_t n = 0;
            for (const auto& t : r.s().transcript) n += t.text.find(why) != std::string::npos ? 1 : 0;
            return n;
        };
        CHECK(notices() == 1);
        CHECK(r.say("second words").is_ok() && r.s().queue.size() == 2 && r.s().queue[1].text == "second words");
        CHECK(notices() == 2);
        // It is stored: a server's restart keeps both, in order.
        r.reopen();
        CHECK(r.s().queue.size() == 2 && r.s().queue[0].text == "first words");
        // The cause is gone: the next prompt starts the driver, and what waited goes before it, each once.
        set(r).clear();
        CHECK(r.say("third words").is_ok());
        CHECK(r.sent() == "first" && r.s().open_turn != 0 && r.s().queue.size() == 2);
    }
}

void a_stop_keeps_its_rules() {
    Rig r;
    r.add();
    CHECK(r.mgr->blank_slate("1").is_ok());
    CHECK(r.s().stopped_by_person);
    CHECK(r.say("another AI's", true).is_ok());         // held by the stop
    r.login_refuses = "no-credential: none";
    CHECK(r.say("first words").is_ok());
    CHECK(r.s().queue.size() == 2 && r.s().queue[0].text == "first words" && r.s().queue[1].is_peer);
    CHECK(!r.s().stopped_by_person);                    // the person's prompt ended the stop, sent or not
}

void an_ais_prompt_stays_its_senders() {
    Rig r;
    r.add();
    r.login_refuses = "no-credential: none";
    CHECK(!r.say("another AI's", true).is_ok());
    CHECK(r.s().queue.empty() && !r.said("Not sent yet"));
}

// A hold for a sign-in does not refuse the person's prompt: it lifts the hold and tries it again (sign_in.cpp, v1
// supervisor.cpp:927-932). Refused once more, the next is again the try, and nothing said meanwhile is lost.
void a_sign_in_hold_is_tried_again() {
    Rig r;
    r.admin = true;  // the Mock driver speaks the drivers' protocol; only an admin seat may start one
    r.add(Harness::Mock);
    const auto refused = [&](std::uint64_t turn) {
        proto::Error gone;
        gone.turn = turn;
        gone.cause = "signed out";
        gone.code = proto::ErrorCode::NoCredential;
        r.host.inner.enqueue_stdout_all(proto::encode_driver_message(gone));
        CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
        CHECK(r.s().sign_in_held && r.s().open_turn == 0);
    };
    CHECK(r.say("first words").is_ok() && r.s().open_turn == 1);
    refused(1);
    CHECK(r.say("second words").is_ok() && r.s().open_turn == 2 && !r.s().sign_in_held);
    CHECK(r.say("third words").is_ok() && r.s().queue.size() == 1);
    refused(2);
    CHECK(r.s().queue.size() == 1 && r.s().queue[0].text == "third words");
}

// A start stores the session before the driver runs: what it stores still has the kept prompt, so a server that dies
// there has not lost it.
void stored_through_the_start() {
    Rig r;
    r.add();
    r.wall_refuses = "wall refused: x";
    CHECK(r.say("first words").is_ok());
    r.wall_refuses.clear();
    std::size_t stored = 0;
    r.host.at_spawn = [&] {
        st::Bytes raw;
        SessionSnapshot snap;
        CHECK(r.store->try_get_bytes(std::string(DriverSessionManager::kSessionKind), "1", raw));
        CHECK(decode_session_record(raw, snap).is_ok());
        stored = snap.queue.size();
    };
    CHECK(r.say("second words").is_ok());
    CHECK(stored == 2 && r.sent() == "first" && r.s().queue.size() == 1);
}

// Another tab's prompt ends this one's stop: its driver will not start either, which is no failure of that prompt.
void the_end_of_a_stop_is_no_failure() {
    Rig r;
    r.add();
    CHECK(r.mgr->blank_slate("1").is_ok());
    CHECK(r.say("another AI's", true).is_ok());
    r.login_refuses = "no-credential: none";
    CHECK(r.mgr->end_stop_by_person("1", ++r.now).is_ok());
    CHECK(!r.s().stopped_by_person && r.s().queue.size() == 1);
}

// Ending a stop in another tab cannot lift a launch refusal when there is nothing here to try.
void the_end_of_an_empty_stop_keeps_the_refusal() {
    Rig r;
    r.add();
    r.login_refuses = "no-credential: none";
    CHECK(r.say("stopped words").is_ok());
    CHECK(r.mgr->start_is_refused("1") && r.s().driver_down && r.s().queue.size() == 1);
    CHECK(r.mgr->blank_slate("1").is_ok() && r.s().queue.empty());
    CHECK(r.mgr->end_stop_by_person("1", ++r.now).is_ok());
    CHECK(!r.s().stopped_by_person && r.s().queue.empty());
    CHECK(r.mgr->start_is_refused("1") && r.s().driver_down && r.host.spawned == 0);
    r.login_refuses.clear();
    CHECK(r.say("new words").is_ok() && r.host.spawned == 1);
}

// A start whose process does not come up, or ends before its first line, has failed: nothing it needs is missing. The
// prompt is kept, the polls try it again, and after three in a row it is held and said once (v1 supervisor.cpp:1893-1929);
// the next prompt tries from a count of 0.
void a_failed_start_is_tried_three_times() {
    for (const Harness h : {Harness::Muse, Harness::Claude}) {
        for (const bool spawns : {true, false}) {
            Rig r;
            r.add(h);
            int tries = 0;
            r.host.at_try = [&] { ++tries; };
            r.host.ends_at_once = spawns;
            if (!spawns) r.host.refuses = "no such program";
            CHECK(r.say("first words").is_ok() && tries == 1);
            CHECK(r.s().queue.size() == 1 && r.s().open_turn == 0 && r.s().failed_starts == 1 && !r.said("Not sent yet"));
            // Past the recovery's waits, 5 s, 30 s and 120 s, and long after.
            for (const std::uint64_t wait : {1, 5'000, 30'000, 120'000, 1, 1, 600'000, 1}) {
                r.now += wait;
                (void)r.mgr->poll_session("1", 0, r.now);
                (void)r.mgr->poll_session("1", 0, ++r.now);
            }
            CHECK(tries == 3 && r.s().starts_held && r.s().queue.size() == 1);
            CHECK(r.said("failed starts in a row"));
            r.host.ends_at_once = false;
            r.host.refuses.clear();
            CHECK(r.say("second words").is_ok() && tries == 4 && !r.s().starts_held);
            // Muse opens its session first, so both still wait for it, in order; Claude has the first of them.
            CHECK(r.s().queue.size() == (h == Harness::Muse ? 2u : 1u));
            CHECK(r.sent() == (h == Harness::Muse ? "" : "first"));
        }
    }
}

// Refused for want of something: no failure, no count, and no try by the polls, however long.
void a_refused_start_is_not_tried_by_itself() {
    Rig r;
    r.add();
    int tries = 0;
    r.host.at_try = [&] { ++tries; };
    r.wall_refuses = "wall refused: a directory";
    CHECK(r.say("first words").is_ok());
    for (int i = 0; i < 20; ++i) CHECK(r.mgr->poll_session("1", 0, r.now += 60'000).is_ok());
    CHECK(tries == 0 && r.s().failed_starts == 0 && !r.s().starts_held && r.s().queue.size() == 1);
    CHECK(r.mgr->start_is_refused("1"));
    r.wall_refuses.clear();
    CHECK(r.say("second words").is_ok() && tries == 1 && r.sent() == "first" && !r.mgr->start_is_refused("1"));
}

void the_words_are_the_engines() {
    Rig r;
    r.add();
    r.mgr->set_start_refused_words([](const std::string& why) { return "KEPT(" + why + ")"; });
    r.wall_refuses = "wall refused: x";
    CHECK(r.say("first words").is_ok() && r.said("KEPT(wall refused: x)"));
}

void too_large_is_still_refused() {
    Rig r;
    r.add();
    r.wall_refuses = "wall refused: x";
    const std::string huge(64u << 20, 'x');
    CHECK(!r.mgr->submit_prompt("1", huge, &r.turn, false, ++r.now).is_ok());
    CHECK(r.s().queue.empty() && r.s().transcript.empty());
    // It was no prompt, so it ends no stop, here or in the store.
    r.wall_refuses.clear();
    r.host.refuses = "no such program";
    CHECK(r.mgr->blank_slate("1").is_ok());
    CHECK(!r.mgr->submit_prompt("1", huge, &r.turn, false, ++r.now).is_ok() && r.s().stopped_by_person);
    r.reopen();
    CHECK(r.s().stopped_by_person);
}

void codex_is_no_exception() {
    Rig r;
    r.add(Harness::Codex);
    r.wall_refuses = "wall refused: a directory";
    CHECK(r.say("first words").is_ok() && r.s().queue.size() == 1);
    CHECK(r.say("second words").is_ok() && r.s().queue.size() == 2 && r.s().queue[0].text == "first words");
}

// The same where every start waits for the AI's definition first: a login that is not there is found by the start that
// waited, and is a missing login all the same. It is no failed start, other AIs' messages wait for it, and its landing gets
// the prompt sent, after a server's restart too.
void a_missing_login_after_the_wait() {
    for (const bool restart : {false, true}) {
        Rig r;
        const auto needs = [&] { r.mgr->set_definition_required([](const std::string&) { return true; }); };
        const auto land = [&] {
            CommittedInstructionsResult def;
            def.prompt_text = "You are a made-up AI.";
            def.commit_sha = std::string(40, 'a');
            for (const auto& id : r.mgr->take_wanted_definitions()) (void)r.mgr->definition_landed(id, Status::ok(), def, ++r.now);
        };
        needs();
        r.add();
        r.login_refuses = "no-credential: the account acct-a is not logged in";
        CHECK(r.say("first words").is_ok() && r.s().queue.size() == 1 && r.mgr->start_waits("1"));
        land();
        CHECK(r.s().sign_in_held && r.mgr->account_signed_out("acct-a") && r.s().failed_starts == 0);
        CHECK(r.s().queue.size() == 1 && r.said("is not logged in"));
        CHECK(!r.say("another AI's", true).is_ok());
        if (restart) {
            r.reopen();
            needs();
        }
        r.login_refuses.clear();
        (void)r.mgr->clear_account_sign_in_hold("acct-a", ++r.now);
        land();
        for (int i = 0; i < 3; ++i) CHECK(r.mgr->poll_session("1", 0, ++r.now).is_ok());
        CHECK(r.sent() == "first" && r.s().open_turn != 0 && r.s().queue.empty() && !r.s().driver_down);
    }
}

// /logout ends a start that waited for its login: refused with the login's own words (no-credential, so the
// gate holds it for the sign-in), the prompt kept at the front of the queue and said once. No driver tried to
// start, so no failed start is counted.
void a_signed_out_wait_is_refused() {
    Rig r;
    r.mgr->set_login_gate([](const SessionConfig&, std::string&) { return DriverSessionManager::StartAnswer::Waits; });
    r.add();
    CHECK(r.say("first words").is_ok() && r.mgr->start_waits("1"));
    r.mgr->login_lost("acct-a", ++r.now);
    CHECK(!r.mgr->start_waits("1") && r.mgr->start_is_refused("1"));
    const auto& s = r.s();
    CHECK(s.queue.size() == 1 && s.queue[0].text == "first words" && !s.queue[0].is_peer && !s.queue[0].is_wake);
    CHECK(s.sign_in_held && s.driver_down && s.failed_starts == 0);
    std::size_t said = 0;
    for (const auto& t : s.transcript) said += t.text.find("no-credential: the account acct-a is signed out") != std::string::npos ? 1 : 0;
    CHECK(said == 1);
}

// The refusal ends the wait and is said once. No driver tried to start, so no failed start is counted.
void a_refusal_ends_the_wait_before_it() {
    Rig r;
    r.mgr->set_definition_required([](const std::string&) { return true; });
    r.add();
    CHECK(r.say("first words").is_ok() && r.mgr->start_waits("1"));
    CHECK(r.mgr->take_wanted_definitions().size() == 1);
    r.mgr->set_start_refusal([](const SessionConfig&) { return std::string("it belongs on another machine"); });
    CHECK(r.say("second words").is_ok() && !r.mgr->start_waits("1"));
    CHECK(r.mgr->definition_landed("1", Status::ok(), CommittedInstructionsResult{}, ++r.now).is_ok());
    std::size_t said = 0;
    for (const auto& t : r.s().transcript) said += t.text.find("another machine") != std::string::npos ? 1 : 0;
    CHECK(said == 1 && r.s().queue.size() == 2 && r.mgr->start_is_refused("1"));
    CHECK(r.s().driver_down && !r.s().starts_held && r.s().failed_starts == 0);
}

}  // namespace

int main() {
    kept_whatever_refuses();
    a_stop_keeps_its_rules();
    an_ais_prompt_stays_its_senders();
    a_sign_in_hold_is_tried_again();
    stored_through_the_start();
    the_end_of_a_stop_is_no_failure();
    the_end_of_an_empty_stop_keeps_the_refusal();
    a_failed_start_is_tried_three_times();
    a_refused_start_is_not_tried_by_itself();
    the_words_are_the_engines();
    too_large_is_still_refused();
    codex_is_no_exception();
    a_missing_login_after_the_wait();
    a_signed_out_wait_is_refused();
    a_refusal_ends_the_wait_before_it();
    std::printf("refused_start_test: ok\n");
    return 0;
}
