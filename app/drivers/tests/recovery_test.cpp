// A session that breaks while the server runs carries on by itself (recovery.h), as v1.0.80's Supervisor
// (src/server/supervisor.cpp owe, recover, tick): each case once, with v1's own waits. The walk (owed_work_walk.cpp)
// covers the orders. Time is an argument: nothing here waits.
#include "owed_work_rig.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <stdexcept>

namespace {

using namespace nexus::app::drivers;
using test::ServerRig;

int g_checks = 0;

#define CHECK(x)                                                               \
    do {                                                                       \
        ++g_checks;                                                            \
        if (!(x)) {                                                            \
            std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", __LINE__, #x); \
            std::exit(1);                                                      \
        }                                                                      \
    } while (0)

constexpr const char* kGoOn = "The session was interrupted. Please continue";

bool poll(ServerRig& r, std::uint64_t now) { return r.mgr->poll_session("s", 0, now).is_ok(); }

proto::DriverMessage done(const ServerRig& r, proto::Outcome o = proto::Outcome::Ok) {
    proto::Done d;
    d.turn = r.snap().open_turn;
    d.outcome = o;
    return d;
}

proto::DriverMessage failed(const ServerRig& r, proto::ErrorCode code = proto::ErrorCode::Harness) {
    proto::Error e;
    e.turn = r.snap().open_turn;
    e.code = code;
    e.cause = "made-up failure";
    return e;
}

proto::DriverMessage children(std::uint32_t n) {
    proto::ChildAgents ca;
    ca.count = n;
    for (std::uint32_t i = 0; i < n; ++i) ca.labels.push_back("agent " + std::to_string(i));
    return ca;
}

void prompt(ServerRig& r, const char* text, std::uint64_t now) {
    const Status st = r.mgr->submit_prompt("s", text, nullptr, false, now);
    if (!st.is_ok()) std::fprintf(stderr, "prompt \"%s\": %s\n", text, st.message().c_str());
    CHECK(st.is_ok());
}

bool notice(const ServerRig& r, const char* words) {
    for (const auto& t : r.snap().transcript)
        if (t.kind == SessionSnapshot::TranscriptItem::Kind::Notice && t.text.find(words) != std::string::npos) return true;
    return false;
}

// v1 abandon, recover: the driver dies in a turn. Red at once; after 5 s a fresh one, told to go on, and the cut
// prompt is never sent again.
void a_driver_that_dies_in_a_turn() {
    ServerRig r(Harness::Mock);
    prompt(r, "the cut one", 10'000);
    r.host.inject_crash_all(9);
    CHECK(poll(r, 10'100));
    CHECK(r.snap().driver_down && r.snap().last_turn_errored && r.snap().open_turn == 0);
    CHECK(poll(r, 15'099) && !r.snap().driver_alive && r.count(kGoOn) == 0);
    CHECK(poll(r, 15'100) && r.snap().driver_alive && r.count(kGoOn) == 1);
    CHECK(!r.snap().driver_down && !r.snap().last_turn_errored && r.snap().open_turn_is_wake);
    CHECK(r.count("the cut one") == 1 && r.count("RETURNED: driver exited") == 1 && r.refusing.tries == 2);
    CHECK(r.say(done(r), 16'000));
    CHECK(poll(r, 900'000) && r.count(kGoOn) == 1);
}

// v1 advance: what waits behind the dead driver goes at once, on a fresh one; its turn settles the recovery.
void what_waits_goes_at_once() {
    ServerRig r(Harness::Mock);
    prompt(r, "the cut one", 10'000);
    prompt(r, "the waiting one", 10'001);
    r.host.inject_crash_all(9);
    CHECK(poll(r, 10'100) && !r.snap().driver_alive);  // the bus sees the old one gone first
    CHECK(poll(r, 10'101) && r.snap().driver_alive && r.count("the waiting one") == 1);
    CHECK(r.say(done(r), 10'200));
    CHECK(poll(r, 60'000) && r.count(kGoOn) == 0);
}

// v1 close: a turn that ends in an error of the harness's, said as an Error or as a failed Done (Claude's is_error).
void a_failed_turn_goes_on_with_a_fresh_driver() {
    for (const bool as_done : {false, true}) {
        ServerRig r(Harness::Mock);
        prompt(r, "work", 10'000);
        CHECK(r.say(as_done ? done(r, proto::Outcome::Error) : failed(r), 10'100));
        CHECK(r.snap().open_turn == 0 && r.snap().driver_alive && r.snap().last_turn_errored);
        CHECK(poll(r, 15'099) && r.refusing.tries == 1 && r.snap().queue.empty());
        CHECK(poll(r, 15'100) && r.snap().queue.size() == 1);  // the idle driver is asked to end, and has its grace
        CHECK(poll(r, 15'200) && r.refusing.tries == 1);
        CHECK(poll(r, 17'100) && r.refusing.tries == 2 && r.count(kGoOn) == 1);
        // Ended by nexus: no crash. It is told why (v1 recoveredWhy).
        CHECK(!r.snap().driver_down && r.count("[nexus: Your last turn ended in an error its driver reported: ") == 1);
        CHECK(r.count("nexus started your driver again") == 1 && r.count("RETURNED") == 0);
    }
}

// v1 recover, keepsWork: a harness that still runs what the AI started is kept, and told on the same driver.
void a_driver_with_background_work_is_kept() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 10'000);
    CHECK(r.say(children(2), 10'050));
    CHECK(r.say(failed(r), 10'100));
    CHECK(poll(r, 15'100) && r.refusing.tries == 1 && r.count(kGoOn) == 1);
    CHECK(r.snap().child_count == 2 && r.snap().open_turn_is_wake);
    CHECK(r.count("made-up failure. Your harness is still up") == 1);
    // Said afresh at each recovery: the first ends an idle driver, the second keeps one that runs sub-agents.
    ServerRig s(Harness::Mock);
    prompt(s, "work", 10'000);
    CHECK(s.say(failed(s), 10'100) && poll(s, 15'100) && poll(s, 17'100));
    CHECK(s.count("nexus started your driver again") == 1 && s.refusing.tries == 2);
    CHECK(s.say(children(1), 17'200) && s.say(failed(s), 17'300) && poll(s, 47'300));
    CHECK(s.count(kGoOn) == 2 && s.refusing.tries == 2);
    CHECK(s.count("Your harness is still up") == 1 && s.count("nexus started your driver again") == 1);
}

// A write that throws may have reached the driver: that turn is over, and what waits behind it goes at the next poll.
void a_write_that_throws_does_not_strand_the_queue() {
    ServerRig r(Harness::Mock);
    int sends = 0;
    r.host.set_reply_handler([&](std::string_view line) -> std::vector<std::string> {
        r.written.emplace_back(line);
        if (++sends == 2) throw std::runtime_error("made-up write failure");
        return {};
    });
    prompt(r, "first", 10'000);
    prompt(r, "second", 10'001);
    prompt(r, "third", 10'002);
    (void)r.say(done(r), 10'100);
    CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1 && r.count("third") == 0);
    CHECK(poll(r, 10'101) && r.count("third") == 1 && r.count("second") == 1);
}

// v1 turnErrorRecovers_: a limit has its own path, and a rate limit was retried by the harness. A missing login is owed a
// go on in v1 too, once the account signs in: v2 leaves that to the sign-in's own work (#2415), and nothing goes before.
void limits_and_logins_owe_nothing() {
    for (const auto code : {proto::ErrorCode::UsageLimit, proto::ErrorCode::ModelLimit, proto::ErrorCode::RateLimit,
                            proto::ErrorCode::NoCredential}) {
        ServerRig r(Harness::Mock);
        prompt(r, "work", 10'000);
        CHECK(r.say(failed(r, code), 10'100));
        for (std::uint64_t t = 11'000; t < 400'000; t += 3'000) CHECK(poll(r, t));
        CHECK(r.count(kGoOn) == 0 && r.refusing.tries == 1);
    }
}

// v1 kMaxRecoveries, recoveryBackoff, recoveryWindow: after 5 s, 30 s and 2 min, then no more until ten minutes have
// passed with the AI well.
void retries_are_spaced_and_bounded() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 10'000);
    std::uint64_t t = 10'000;
    int told = 0;
    for (const std::uint64_t wait : {5'000, 30'000, 120'000}) {
        CHECK(r.say(failed(r), t));
        CHECK(poll(r, t + wait - 1) && r.snap().queue.empty() && r.snap().open_turn == 0);
        CHECK(poll(r, t + wait));
        t += wait + 2'000;
        CHECK(poll(r, t) && r.count(kGoOn) == static_cast<std::size_t>(++told) && r.snap().open_turn != 0);
    }
    CHECK(r.say(failed(r), t));
    CHECK(poll(r, t + 3'600'000) && r.count(kGoOn) == 3 && r.snap().open_turn == 0 && r.snap().last_turn_errored);
    // The person's prompt; a turn that ends well; then the window is over and a failure is owed one again.
    t += 3'600'000;
    prompt(r, "again", t);
    CHECK(r.say(done(r), t + 1) && poll(r, t + 2));
    prompt(r, "more", t + 3);
    CHECK(r.say(failed(r), t + 4));
    CHECK(poll(r, t + 5'004) && poll(r, t + 7'004) && r.count(kGoOn) == 4);
}

// A crash at each go on: three drivers in a row that never finished a turn, and it is said (v1 maxFailedStarts).
void crash_after_crash_stops_and_says_so() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 10'000);
    for (std::uint64_t t = 10'000; t < 2'000'000; t += 1'000) {
        r.host.inject_crash_all(9);
        CHECK(poll(r, t));
    }
    CHECK(r.refusing.tries == 3 && r.snap().starts_held && r.snap().driver_down);
    CHECK(notice(r, "nexus stopped starting ada's driver after 3 failed starts in a row. The last: it was ended by signal 9."));
    prompt(r, "try again", 2'000'000);
    CHECK(r.snap().driver_alive && r.count("try again") == 1);
}

// v1 recoveryDue and blankSlate: the person's stop is not undone, and work they stopped is not taken up again.
void a_stopped_ai_is_not_told() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 10'000);
    r.host.inject_crash_all(9);
    CHECK(poll(r, 10'100));
    CHECK(r.mgr->blank_slate("s").is_ok());
    CHECK(poll(r, 60'000) && !r.snap().driver_alive && r.snap().stopped_by_person);
    prompt(r, "something else", 60'001);
    CHECK(r.say(done(r), 60'100) && poll(r, 300'000) && r.count(kGoOn) == 0);
    // A turn that fails while it is being stopped, too, and one whose driver dies then.
    for (const bool dies : {false, true}) {
        ServerRig s(Harness::Mock);
        prompt(s, "work", 10'000);
        CHECK(s.mgr->blank_slate("s").is_ok());
        prompt(s, "instead", 10'050);
        if (dies) {
            s.host.inject_crash_all(9);
            CHECK(poll(s, 10'100) && poll(s, 10'101));
        } else {
            CHECK(s.say(failed(s), 10'100));
        }
        CHECK(s.count("instead") == 1 && s.say(done(s), 10'200));
        CHECK(poll(s, 300'000) && s.count(kGoOn) == 0);
    }
}

// While the credits are out the recovery waits for their reset (v1 creditsHeld).
void a_recovery_waits_for_the_credits() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 10'000);
    proto::Error limit;  // names no turn: the account is out, the turn goes on
    limit.cause = "limit";
    limit.code = proto::ErrorCode::UsageLimit;
    limit.resets_at = 4'000;
    CHECK(r.say(limit, 10'050) && r.snap().open_turn != 0);
    CHECK(r.say(failed(r), 10'100));
    CHECK(poll(r, 60'000) && r.count(kGoOn) == 0 && r.snap().queue.empty());
    bool woke = false;
    CHECK(r.mgr->check_session_credit_reset("s", 4'000'000, woke).is_ok());
    CHECK(poll(r, 4'000'001) && poll(r, 4'002'001) && poll(r, 4'002'002));
    CHECK(r.count(kGoOn) == 1);
}

// v1 markWorking: a server that ends in the wait leaves the mark, and the next one tells the AI at once.
void a_restart_in_the_wait_tells_it() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 10'000);
    r.host.inject_crash_all(9);
    CHECK(poll(r, 10'100) && r.snap().go_on_owed);
    CHECK(r.start_server(11'000));
    CHECK(!r.snap().driver_down && !r.snap().go_on_owed);
    CHECK(poll(r, 11'000) && poll(r, 11'001) && r.count(kGoOn) == 1);
    CHECK(r.say(done(r), 11'100) && poll(r, 60'000) && r.count(kGoOn) == 1);
}

// The server stopped plainly, or killed, beside an idle AI: it is not down, and its next message starts its driver
// (v1 supervisor.cpp:177-206, 2172). Only the end no server saw is said to the AI.
void an_idle_ai_is_not_down_after_a_restart() {
    for (const bool killed : {false, true}) {
        ServerRig r(Harness::Mock);
        prompt(r, "work", 10'000);
        CHECK(r.say(done(r), 10'100) && r.snap().driver_alive);
        if (!killed) r.mgr->shutdown();
        CHECK(r.start_server(20'000));
        CHECK(!r.snap().driver_down && !r.snap().durable_live && r.snap().queue.empty());
        CHECK(r.snap().return_owed == (killed ? 1u : 0u));
        CHECK(r.mgr->session_activity("s", 20'000) == SessionActivity::Idle);
        CHECK(poll(r, 20'000) && poll(r, 20'001) && r.refusing.tries == 1);  // idle: nothing starts by itself
        CHECK(r.mgr->submit_prompt("s", "ANOTHER-AIS-MAIL", nullptr, true, 20'002).is_ok());
        CHECK(r.snap().driver_alive && r.count("ANOTHER-AIS-MAIL") == 1 && r.count(kGoOn) == 0);
        CHECK(r.count("RETURNED") == (killed ? 1u : 0u));
    }
}

// v1 stopOpen and tick: ten seconds for the stopped turn's end, then its driver is ended and what waits goes on.
void a_hung_stop_ends_the_driver() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 10'000);
    CHECK(poll(r, 10'500));
    CHECK(r.mgr->blank_slate("s").is_ok());
    prompt(r, "Hello", 12'000);
    CHECK(r.snap().queue.size() == 1 && r.count("Hello") == 0);
    // A second stop does not start the wait anew.
    CHECK(poll(r, 20'499) && r.snap().open_turn != 0 && r.snap().driver_alive);
    CHECK(poll(r, 20'500) && r.snap().open_turn == 0 && !r.snap().driver_alive);
    CHECK(notice(r, "ada's driver did not end the stopped turn within 10 seconds, so it was ended."));
    CHECK(poll(r, 20'501) && poll(r, 20'502));
    CHECK(r.snap().driver_alive && r.count("Hello") == 1 && r.host.running() == 1);
    CHECK(r.say(done(r), 20'600) && poll(r, 300'000) && r.count(kGoOn) == 0);
    // Nobody prompted: it stays stopped, with no driver.
    ServerRig s(Harness::Mock);
    prompt(s, "work", 10'000);
    CHECK(s.mgr->blank_slate("s").is_ok());
    CHECK(s.mgr->blank_slate("s").is_ok());
    CHECK(poll(s, 20'000) && s.snap().open_turn == 0 && poll(s, 300'000));
    CHECK(!s.snap().driver_alive && s.snap().stopped_by_person && s.refusing.tries == 1);
    // One that ends its turn in time is left alone.
    ServerRig u(Harness::Mock);
    prompt(u, "work", 10'000);
    CHECK(u.mgr->blank_slate("s").is_ok() && u.say(done(u, proto::Outcome::Stopped), 19'000));
    prompt(u, "next", 19'001);
    CHECK(poll(u, 60'000) && u.snap().open_turn != 0 && u.refusing.tries == 1);
}

// A stop covers the background work even if the turn ends before the interrupt or during its grace.
void stopped_children_share_the_original_deadline() {
    for (bool already_idle : {false, true}) {
        ServerRig r(Harness::Mock);
        prompt(r, "work", 10'000);
        CHECK(r.say(children(1), 10'100));
        if (already_idle) CHECK(r.say(done(r), 10'200));
        CHECK(poll(r, 10'500) && r.mgr->blank_slate("s").is_ok());
        if (!already_idle) CHECK(r.say(done(r, proto::Outcome::Stopped), 15'500));
        CHECK(r.snap().open_turn == 0 && r.snap().stopped_children);
        CHECK(r.mgr->blank_slate("s").is_ok());  // another stop cannot buy more time
        CHECK(r.mgr->end_stop_by_person("s", 16'000).is_ok());
        CHECK(poll(r, 20'499) && r.snap().driver_alive && r.snap().child_count == 1);
        CHECK(poll(r, 20'500) && !r.snap().driver_alive && r.snap().child_count == 0);
        CHECK(notice(r, "did not stop its background work within 10 seconds"));
        CHECK(poll(r, 30'000) && r.host.running() == 0 && r.count(kGoOn) == 0);
    }
}

void a_child_deadline_cannot_end_fresh_work() {
    for (bool fresh : {false, true}) {
        ServerRig r(Harness::Mock);
        prompt(r, "work", 10'000);
        CHECK(r.say(children(1), 10'100) && r.say(done(r), 10'200));
        CHECK(r.mgr->blank_slate("s").is_ok());
        if (fresh) {
            prompt(r, "next", 11'000);
            CHECK(r.snap().open_turn != 0 && r.count("next") == 1);
        } else {
            CHECK(r.say(children(0), 11'000));
        }
        CHECK(poll(r, 21'000) && r.snap().driver_alive && r.refusing.tries == 1);
        if (fresh) CHECK(r.say(done(r), 21'100));
        CHECK(poll(r, 30'000) && r.snap().driver_alive && r.count(kGoOn) == 0);
    }
}

void a_child_first_reported_after_done_while_stopped_has_a_deadline() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 10'000);
    CHECK(r.mgr->blank_slate("s").is_ok());
    CHECK(r.say(done(r, proto::Outcome::Stopped), 11'000));
    CHECK(r.snap().open_turn == 0 && r.snap().child_count == 0 && r.snap().stopped_by_person);
    CHECK(r.say(children(1), 13'000) && r.snap().stopped_children);
    CHECK(r.say(children(1), 18'000));  // a repeated report cannot extend the wait
    CHECK(poll(r, 22'999) && r.snap().driver_alive);
    CHECK(poll(r, 23'000) && !r.snap().driver_alive && r.snap().child_count == 0);
    CHECK(poll(r, 30'000) && r.snap().stopped_by_person && r.host.running() == 0 && r.count(kGoOn) == 0);
}

void a_refused_turn_end_keeps_the_stop_deadline() {
    for (bool error : {false, true}) {
        ServerRig r(Harness::Mock);
        prompt(r, "work", 10'000);
        const auto turn = r.snap().open_turn;
        CHECK(r.mgr->blank_slate("s").is_ok());
        r.mem.refuse_next_commit = true;
        CHECK(!r.say(error ? failed(r) : done(r, proto::Outcome::Stopped), 15'000));
        CHECK(!r.mem.refuse_next_commit && !r.mgr->store_failed() && r.snap().open_turn == turn);
        CHECK(poll(r, 19'999) && r.snap().driver_alive);
        CHECK(poll(r, 20'000) && !r.snap().driver_alive && r.snap().open_turn == 0);
        CHECK(poll(r, 30'000) && r.count(kGoOn) == 0);
    }
}

void a_stop_before_the_first_clock_sample_gets_the_full_grace() {
    ServerRig r(Harness::Mock);
    CHECK(r.start_server(0));
    prompt(r, "work", 0);
    CHECK(r.mgr->blank_slate("s").is_ok() && poll(r, 0));
    CHECK(poll(r, 50'000) && r.snap().driver_alive);
    CHECK(poll(r, 0) && poll(r, 59'999) && r.snap().driver_alive);
    CHECK(poll(r, 60'000) && !r.snap().driver_alive && r.count(kGoOn) == 0);
}

// The harnesses that open a session first: a boot that fails is tried again after 5 s and 30 s, the prompt kept; three
// in a row stop it.
void a_boot_that_fails_is_tried_again() {
    for (const Harness h : {Harness::Codex, Harness::Grok, Harness::Muse}) {
        ServerRig r(h);
        // The mock host records the launch without executing the wall helper.
        r.mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                   std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
        prompt(r, "queued", 10'000);
        CHECK(r.refusing.tries == 1 && r.snap().queue.size() == 1);
        r.host.exit_all(1);
        for (std::uint64_t t = 10'100; t < 10'110; ++t) (void)poll(r, t);
        CHECK(r.snap().driver_down && r.snap().queue.size() == 1 && r.refusing.tries == 1);
        (void)poll(r, 15'000);
        CHECK(r.refusing.tries == 1);
        (void)poll(r, 15'110);
        CHECK(r.refusing.tries == 2 && !r.snap().driver_down);
        r.host.exit_all(1);
        for (std::uint64_t t = 15'200; t < 15'210; ++t) (void)poll(r, t);
        (void)poll(r, 45'100);
        CHECK(r.refusing.tries == 2);
        (void)poll(r, 45'210);
        CHECK(r.refusing.tries == 3);
        r.host.exit_all(1);
        for (std::uint64_t t = 45'300; t < 3'000'000; t += 10'000) (void)poll(r, t);
        CHECK(r.refusing.tries == 3 && r.snap().starts_held && r.snap().driver_down && r.snap().queue.size() == 1);
        CHECK(notice(r, "failed starts in a row"));
    }
}

// Three failed starts hold it; the person's next prompt is kept and tried three times more, never left in the queue
// with nobody trying (v1 prompt, exited).
void a_prompt_after_the_hold_is_tried_again() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 10'000);
    r.host.inject_crash_all(9);
    CHECK(poll(r, 10'100));
    r.refusing.refuse = true;
    for (std::uint64_t t = 15'100; t < 15'200; ++t) (void)poll(r, t);
    CHECK(r.snap().starts_held && r.snap().queue.size() == 1);
    const int tries = r.refusing.tries;
    prompt(r, "again", 20'000);
    CHECK(r.snap().queue.size() == 2 && r.refusing.tries == tries + 1);
    (void)poll(r, 20'001);
    CHECK(r.refusing.tries == tries + 2);
    r.refusing.refuse = false;
    CHECK(poll(r, 20'002) && r.count(kGoOn) == 1);
    CHECK(r.say(done(r), 20'100) && r.count("again") == 1);
}

// The person prompted the AI in another tab: what this one held goes, though its driver is gone.
void a_stop_ended_elsewhere_lets_mail_go() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 10'000);
    CHECK(r.mgr->blank_slate("s").is_ok());
    CHECK(r.mgr->submit_prompt("s", "ANOTHER-AIS-MAIL", nullptr, true, 10'001).is_ok());
    r.host.inject_crash_all(9);
    for (std::uint64_t t = 10'100; t < 10'110; ++t) CHECK(poll(r, t));
    CHECK(r.snap().driver_down && r.count("ANOTHER-AIS-MAIL") == 0);
    CHECK(r.mgr->end_stop_by_person("s", 10'200).is_ok());
    CHECK(poll(r, 10'201) && r.count("ANOTHER-AIS-MAIL") == 1 && r.count(kGoOn) == 0);
}

// The credits hold what the person did not ask for; a prompt they give while an idle driver ends goes at once.
void a_prompt_given_as_the_driver_ends_passes_the_credits() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 10'000);
    CHECK(r.say(done(r), 10'100));
    proto::Error limit;
    limit.cause = "limit";
    limit.code = proto::ErrorCode::RateLimit;
    limit.resets_at = 4'000;
    CHECK(r.say(limit, 10'200));
    CHECK(r.mgr->stop_idle_for_upgrade("s", 10'300).is_ok());
    prompt(r, "typed meanwhile", 10'400);
    CHECK(r.count("typed meanwhile") == 0);
    CHECK(poll(r, 12'300) && r.count("typed meanwhile") == 1);
}

// What the last server saw fail is not failed now: v1 keeps both marks in memory.
void a_restart_shows_no_old_failure() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 10'000);
    CHECK(r.say(done(r), 10'100));
    r.host.exit_all(1);
    CHECK(poll(r, 10'200) && r.snap().last_turn_errored && r.snap().last_exit_status == 1);
    CHECK(r.start_server(11'000));
    CHECK(!r.snap().last_turn_errored && !r.snap().last_exit_status && r.snap().last_error_message.empty());
    CHECK(r.mgr->session_activity("s", 11'000) == SessionActivity::Idle);
}

// A clock set back makes nothing wait longer than its own wait.
void a_clock_set_back_does_not_hold_it() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 5'000'000);
    r.host.inject_crash_all(9);
    CHECK(poll(r, 5'000'000) && poll(r, 1'000'000));
    CHECK(poll(r, 1'004'999) && r.count(kGoOn) == 0 && poll(r, 1'005'000) && r.count(kGoOn) == 1);
    CHECK(r.mgr->blank_slate("s").is_ok());
    CHECK(poll(r, 500'000) && r.snap().open_turn != 0 && poll(r, 510'000) && r.snap().open_turn == 0);
}

// /clear drops what a recovery would go on with; /restart waits for the person's prompt; a closed tab is owed nothing.
void clear_restart_and_a_closed_tab() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 10'000);
    CHECK(r.say(failed(r), 10'100));
    CHECK(r.mgr->clear_session_context("s").is_ok());
    CHECK(poll(r, 60'000) && poll(r, 63'000) && r.count(kGoOn) == 0 && !r.snap().go_on_owed);
    // /compact too, in the store as well: a server that starts then tells the AI nothing to go on.
    ServerRig k(Harness::Mock);
    prompt(k, "work", 10'000);
    CHECK(k.say(failed(k), 10'100) && k.snap().go_on_owed);
    DriverSessionManager::Compacted done{};
    CHECK(k.mgr->compact_session("s", 10'200, done).is_ok() && done == DriverSessionManager::Compacted::Done);
    const auto stored = whole_session_record(*k.store, "s");
    SessionSnapshot kept;
    CHECK(stored && decode_session_record(nexus::app::store::ByteSpan(stored->value), kept).is_ok() && !kept.go_on_owed);
    ServerRig s(Harness::Mock);
    prompt(s, "work", 10'000);
    s.host.inject_crash_all(9);
    CHECK(poll(s, 10'100));
    CHECK(s.mgr->restart_driver("s", 10'200).is_ok());
    for (std::uint64_t t = 10'300; t < 200'000; t += 1'000) (void)poll(s, t);
    CHECK(s.count(kGoOn) == 0);
    ServerRig c(Harness::Mock);
    prompt(c, "work", 10'000);
    c.host.inject_crash_all(9);
    CHECK(poll(c, 10'100) && c.snap().go_on_owed);
    c.mgr->set_live_session([](const std::string&) { return false; });
    CHECK(poll(c, 60'000) && c.count(kGoOn) == 0 && !c.snap().go_on_owed);
}

// A new build takes the driver over with the recovery it is owed, at its own time.
void a_handover_carries_it() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 10'000);
    CHECK(r.say(children(1), 10'050) && r.say(failed(r), 10'100));
    std::map<std::string, HandoverProcessState> held;
    CHECK(r.mgr->detach_session_for_handover("s", held["s"]).is_ok());
    std::unique_ptr<DriverSessionManager> next;
    CHECK(DriverSessionManager::open_for_swap(*r.store, r.refusing, "srv1", "/srv", held, next, {}, 12'000,
                                              [](const std::string&) { return true; }).is_ok());
    r.mgr = std::move(next);
    CHECK(r.snap().driver_alive && r.snap().go_on_owed);
    CHECK(poll(r, 15'099) && r.count(kGoOn) == 0);
    CHECK(poll(r, 15'100) && r.count(kGoOn) == 1 && r.refusing.tries == 1);
}

// A commit that fails in a recovery changes nothing in memory and starts nothing (row 3.8).
void a_failed_commit_leaves_it_owed() {
    ServerRig r(Harness::Mock);
    prompt(r, "work", 10'000);
    r.host.inject_crash_all(9);
    CHECK(poll(r, 10'100));
    r.mem.fail_next_write();
    CHECK(!poll(r, 15'100) && r.mgr->store_failed());
    CHECK(r.snap().driver_down && r.snap().last_turn_errored && r.snap().go_on_owed && r.snap().queue.empty());
    CHECK(r.refusing.tries == 1 && r.count(kGoOn) == 0);
}

// Claude names its conversation with its first line. A driver, or a server, that goes before that leaves nothing to resume:
// the next conversation is told what the person had said, with the files it names, until it has answered, and once.
constexpr const char* kFirst = "FIRST-WORDS of theirs incoming/shot.png";
constexpr const char* kSaidFirst = "The person: FIRST-WORDS of theirs incoming/shot.png";

bool resumes(const ServerRig& r) {
    const auto& argv = r.host.spawned_specs().back().argv;
    return std::find(argv.begin(), argv.end(), "--resume") != argv.end();
}
bool line(ServerRig& r, const char* said, std::uint64_t now) {
    r.host.enqueue_stdout_all(said);
    return poll(r, now);
}
constexpr const char* kNamed = R"({"type":"system","subtype":"init","session_id":"vend-1"})";
constexpr const char* kAnswer = R"({"type":"assistant","message":{"id":"m1","role":"assistant","content":[{"type":"text","text":"On it."}]}})";
constexpr const char* kEnd = R"({"type":"result","subtype":"success","is_error":false,"result":"On it."})";

void first_words_are_told_again(bool server_goes) {
    ServerRig r(Harness::Claude);
    prompt(r, kFirst, 10'000);
    CHECK(r.count("FIRST-WORDS") == 1 && r.snap().vendor_session_id.empty());
    std::uint64_t now = 10'100;
    const auto dies = [&] {
        if (server_goes) {
            CHECK(r.start_server(now));
            CHECK(poll(r, now) && poll(r, now + 1));
        } else {
            r.host.inject_crash_all(9);
            CHECK(poll(r, now) && poll(r, now + 900'000));
        }
        now += 1'000'000;
    };
    dies();
    CHECK(!resumes(r) && r.count(kGoOn) == 1 && r.count(kSaidFirst) == 1 && r.count("fresh harness session") == 1);
    dies();     // that one was not named either
    CHECK(!resumes(r) && r.count(kGoOn) == 2 && r.count(kSaidFirst) == 2);
    CHECK(line(r, kNamed, now) && line(r, kAnswer, now + 1) && line(r, kEnd, now + 2) && r.snap().open_turn == 0);
    prompt(r, "the next", now + 100);
    CHECK(r.count("the next") == 1 && r.count(kSaidFirst) == 2 && r.count("fresh harness session") == 2);
    // Named now: it is resumed, and has them itself.
    dies();
    CHECK(resumes(r) && r.count(kGoOn) == 3 && r.count(kSaidFirst) == 2);
}

// What they wrote into that turn and Claude had not taken comes again itself, and is in no summary beside it.
void words_given_back_come_once() {
    ServerRig r(Harness::Claude);
    prompt(r, kFirst, 10'000);
    prompt(r, "SECOND-WORDS", 10'010);
    CHECK(r.mgr->take_queue("s", "\n\n", 10'020).is_ok());
    const auto before = r.count("SECOND-WORDS");
    r.host.inject_crash_all(9);
    CHECK(poll(r, 10'100) && poll(r, 10'101) && poll(r, 900'000));
    for (std::uint64_t now = 900'100; now < 900'500; now += 100) {
        CHECK(line(r, kNamed, now) && line(r, kAnswer, now + 1) && line(r, kEnd, now + 2) && poll(r, now + 3));
    }
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty());
    CHECK(r.count(kSaidFirst) == 1 && r.count("SECOND-WORDS") == before + 1);
}

// The person's /restart in those seconds: nothing goes on by itself, and their next prompt has the words before it.
void first_words_over_a_restart() {
    ServerRig r(Harness::Claude);
    prompt(r, kFirst, 10'000);
    CHECK(r.mgr->restart_driver("s", 10'100).is_ok());
    CHECK(poll(r, 10'200) && poll(r, 13'000) && poll(r, 13'001));
    CHECK(r.count(kGoOn) == 0 && r.count("FIRST-WORDS") == 1);
    prompt(r, "and now this", 14'000);
    CHECK(poll(r, 14'001) && poll(r, 14'002));
    CHECK(!resumes(r) && r.count("and now this") == 1 && r.count(kSaidFirst) == 1);
}

// What another AI said comes again by the bus, not in a summary.
void a_message_that_was_first_is_the_buss() {
    ServerRig r(Harness::Claude);
    CHECK(r.mgr->submit_prompt("s", "MAIL-FIRST", nullptr, true, 10'000).is_ok());
    r.host.inject_crash_all(9);
    CHECK(poll(r, 10'100) && poll(r, 50'100));
    CHECK(r.count("fresh harness session") == 0 && r.count("The person: ") == 0);
}

}  // namespace

int main() {
    first_words_are_told_again(false);
    first_words_are_told_again(true);
    words_given_back_come_once();
    first_words_over_a_restart();
    a_message_that_was_first_is_the_buss();
    a_driver_that_dies_in_a_turn();
    what_waits_goes_at_once();
    a_failed_turn_goes_on_with_a_fresh_driver();
    a_driver_with_background_work_is_kept();
    a_write_that_throws_does_not_strand_the_queue();
    limits_and_logins_owe_nothing();
    retries_are_spaced_and_bounded();
    crash_after_crash_stops_and_says_so();
    a_stopped_ai_is_not_told();
    a_recovery_waits_for_the_credits();
    a_restart_in_the_wait_tells_it();
    an_idle_ai_is_not_down_after_a_restart();
    a_hung_stop_ends_the_driver();
    stopped_children_share_the_original_deadline();
    a_child_deadline_cannot_end_fresh_work();
    a_child_first_reported_after_done_while_stopped_has_a_deadline();
    a_refused_turn_end_keeps_the_stop_deadline();
    a_stop_before_the_first_clock_sample_gets_the_full_grace();
    a_boot_that_fails_is_tried_again();
    a_prompt_after_the_hold_is_tried_again();
    a_stop_ended_elsewhere_lets_mail_go();
    a_prompt_given_as_the_driver_ends_passes_the_credits();
    a_restart_shows_no_old_failure();
    a_clock_set_back_does_not_hold_it();
    clear_restart_and_a_closed_tab();
    a_handover_carries_it();
    a_failed_commit_leaves_it_owed();
    std::printf("app_drivers_recovery: %d checks passed\n", g_checks);
    return 0;
}
