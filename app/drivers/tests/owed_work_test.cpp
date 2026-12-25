// What a server's restart leaves owed starts by itself (v1.0.80 src/server/supervisor.cpp:171-215, 2172-2175 and
// src/server/drivers.cpp:1099-1175): cut work is told to go on, queued prompts go, each once; a stopped AI stays
// stopped; a hold is waited out. The walk (owed_work_walk.cpp) covers the orders; this states each case once.
#include "owed_work_rig.h"

#include <cstdio>
#include <cstdlib>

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

// The first poll after a server's start only says that the old driver is gone; the next may start one.
void first_poll(ServerRig& r, std::uint64_t now) {
    const int tries = r.refusing.tries;
    CHECK(r.mgr->poll_session("s", 0, now).is_ok());
    CHECK(!r.snap().driver_alive && r.refusing.tries == tries);
}

proto::DriverMessage done(std::uint64_t turn) {
    proto::Done d;
    d.turn = turn;
    d.outcome = proto::Outcome::Ok;
    return d;
}

void a_cut_turn_goes_on_then_what_waited() {
    ServerRig r(Harness::Mock);
    CHECK(r.ok);
    CHECK(r.mgr->submit_prompt("s", "the cut one", nullptr, false, 2000).is_ok());
    CHECK(r.mgr->submit_prompt("s", "the waiting one", nullptr, false, 2001).is_ok());
    CHECK(r.start_server(3000));
    CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 2 && r.count(kGoOn) == 0);
    first_poll(r, 3000);
    CHECK(r.mgr->poll_session("s", 0, 3001).is_ok());
    CHECK(r.snap().driver_alive && r.snap().open_turn_is_wake && r.count(kGoOn) == 1);
    CHECK(r.count("RETURNED: nexus-server restarted") == 1);  // what was cut is said with it
    CHECK(r.count("the waiting one") == 0);
    for (std::uint64_t t = 3002; t < 3010; ++t) CHECK(r.mgr->poll_session("s", 0, t).is_ok());
    CHECK(r.count(kGoOn) == 1);
    CHECK(r.say(done(r.snap().open_turn), 3010));
    CHECK(r.count("the waiting one") == 1 && r.count("the cut one") == 1);  // the cut prompt is never sent again
    CHECK(r.say(done(r.snap().open_turn), 3011));
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty());
    // Nothing owed: the next server starts nothing.
    const int tries = r.refusing.tries;
    CHECK(r.start_server(4000));
    CHECK(r.mgr->poll_session("s", 0, 4001).is_ok());
    CHECK(!r.snap().driver_alive && r.refusing.tries == tries);
}

// v1 DriverState::working: background work alone, with no turn open, is cut work too.
void background_work_is_told_to_go_on() {
    ServerRig r(Harness::Mock);
    CHECK(r.mgr->submit_prompt("s", "start an agent", nullptr, false, 2000).is_ok());
    proto::ChildAgents ca;
    ca.count = 1;
    ca.labels.push_back("audit");
    CHECK(r.say(ca, 2001) && r.say(done(r.snap().open_turn), 2002));
    CHECK(r.snap().open_turn == 0 && r.snap().child_count == 1);
    CHECK(r.start_server(3000));
    CHECK(r.snap().child_count == 0);
    first_poll(r, 3000);
    CHECK(r.mgr->poll_session("s", 0, 3001).is_ok());
    CHECK(r.count(kGoOn) == 1);
}

// Two servers in a row end before the start: one word, one start.
void told_once_over_two_restarts() {
    ServerRig r(Harness::Mock);
    CHECK(r.mgr->submit_prompt("s", "work", nullptr, false, 2000).is_ok());
    CHECK(r.start_server(3000) && r.start_server(4000));
    CHECK(r.snap().queue.size() == 1);
    first_poll(r, 4000);
    CHECK(r.mgr->poll_session("s", 0, 4001).is_ok());
    CHECK(r.count(kGoOn) == 1 && r.snap().queue.empty());
}

void a_stopped_ai_stays_stopped() {
    ServerRig r(Harness::Mock);
    CHECK(r.mgr->submit_prompt("s", "work", nullptr, false, 2000).is_ok());
    CHECK(r.mgr->blank_slate("s").is_ok());
    CHECK(r.mgr->submit_prompt("s", "ANOTHER-AIS-MAIL", nullptr, true, 2001).is_ok());
    CHECK(r.start_server(3000));
    const int tries = r.refusing.tries;
    for (std::uint64_t t = 3001; t < 3010; ++t) CHECK(r.mgr->poll_session("s", 0, t).is_ok());
    CHECK(r.snap().stopped_by_person && !r.snap().driver_alive && r.refusing.tries == tries && r.count(kGoOn) == 0);
    CHECK(r.snap().queue.size() == 1);
    // The person's prompt goes first, then the mail, once.
    CHECK(r.mgr->submit_prompt("s", "go", nullptr, false, 3010).is_ok());
    CHECK(r.snap().open_turn != 0 && !r.snap().open_turn_is_peer && r.count("ANOTHER-AIS-MAIL") == 0);
    CHECK(r.say(done(r.snap().open_turn), 3011));
    CHECK(r.count("ANOTHER-AIS-MAIL") == 1);
}

// v1 supervisor.cpp:201-215: out of credits, the word waits for the reset; then it goes once.
void a_credits_hold_is_waited_out() {
    ServerRig r(Harness::Mock);
    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("s", "work", &turn, false, 2000).is_ok());
    proto::ChildAgents ca;
    ca.count = 1;
    ca.labels.push_back("audit");
    CHECK(r.say(ca, 2001));
    proto::Error e;
    e.cause = "limit";
    e.turn = turn;
    e.code = proto::ErrorCode::UsageLimit;
    e.resets_at = 4000;
    CHECK(r.say(e, 2002));
    CHECK(r.start_server(3000));
    first_poll(r, 3000);
    const int tries = r.refusing.tries;
    CHECK(r.mgr->poll_session("s", 0, 3001).is_ok());
    CHECK(!r.snap().driver_alive && r.refusing.tries == tries && r.count(kGoOn) == 0);
    // The engine's tick at the reset, then its polls.
    bool woke = false;
    CHECK(r.mgr->check_session_credit_reset("s", 4'000'000, woke).is_ok());
    for (std::uint64_t t = 4'000'000; t < 4'000'005; ++t) CHECK(r.mgr->poll_session("s", 0, t).is_ok());
    CHECK(r.snap().open_turn_is_wake && r.count(kGoOn) == 1);
    CHECK(r.say(done(r.snap().open_turn), 4'000'010));
    CHECK(r.snap().open_turn == 0 && r.snap().queue.empty() && r.count("Credits have reset") == 0);
}

// The person's queued prompt waits for the reset too (v1's start is held, supervisor.cpp:201-215): it is not spent on an
// account that is out. Only a prompt they give now is the check.
void a_credits_hold_keeps_the_persons_queue() {
    ServerRig r(Harness::Mock);
    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("s", "work", &turn, false, 2000).is_ok());
    CHECK(r.mgr->submit_prompt("s", "the waiting one", nullptr, false, 2001).is_ok());
    proto::Error e;
    e.cause = "limit";
    e.turn = turn;
    e.code = proto::ErrorCode::UsageLimit;
    e.resets_at = 4000;
    CHECK(r.say(e, 2002));
    CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1);
    CHECK(r.start_server(3000));
    const int tries = r.refusing.tries;
    for (std::uint64_t t = 3000; t < 3010; ++t) CHECK(r.mgr->poll_session("s", 0, t).is_ok());
    CHECK(r.refusing.tries == tries && r.count("the waiting one") == 0 && r.snap().queue.size() == 1);
    bool woke = false;
    CHECK(r.mgr->check_session_credit_reset("s", 4'000'000, woke).is_ok());
    for (std::uint64_t t = 4'000'000; t < 4'000'005; ++t) CHECK(r.mgr->poll_session("s", 0, t).is_ok());
    if (r.snap().open_turn_is_wake) CHECK(r.say(done(r.snap().open_turn), 4'000'010));
    CHECK(r.count("the waiting one") == 1 && r.snap().queue.empty());
}

// The server ended while a /stop was being given to the AI's tabs: this one was not told. The stop is the AI's.
void a_stop_of_the_whole_ai_holds_every_tab() {
    ServerRig r(Harness::Mock);
    CHECK(r.mgr->submit_prompt("s", "work", nullptr, false, 2000).is_ok());
    CHECK(r.start_server(3000));
    bool stopped = true;
    r.mgr->set_ai_stopped([&](const std::string& ai) { return ai == "ada" && stopped; });
    const int tries = r.refusing.tries;
    for (std::uint64_t t = 3000; t < 3010; ++t) CHECK(r.mgr->poll_session("s", 0, t).is_ok());
    CHECK(r.refusing.tries == tries && r.count(kGoOn) == 0);
    stopped = false;  // the person prompted the AI in another tab
    CHECK(r.mgr->poll_session("s", 0, 3010).is_ok());
    CHECK(r.count(kGoOn) == 1);
}

// v1 options_.maxFailedStarts: three tries, then only a prompt tries again; what waited is not lost.
void failed_starts_stop_at_three() {
    ServerRig r(Harness::Mock);
    CHECK(r.mgr->submit_prompt("s", "work", nullptr, false, 2000).is_ok());
    CHECK(r.start_server(3000));
    r.refusing.refuse = true;
    const int tries = r.refusing.tries;
    for (std::uint64_t t = 3001; t < 3020; ++t) (void)r.mgr->poll_session("s", 0, t);
    CHECK(r.refusing.tries == tries + 3 && r.snap().starts_held && r.snap().queue.size() == 1);
    // Down, not at work for ever, and the person is told once.
    CHECK(r.snap().driver_down && r.mgr->session_activity("s", 3020) == SessionActivity::Down);
    CHECK(r.snap().last_turn_errored && r.snap().last_error_code == "start_failed");
    std::size_t told = 0;
    for (const auto& t : r.snap().transcript) told += t.text.find("nexus stopped starting ada's driver") != std::string::npos;
    CHECK(told == 1);
    r.refusing.refuse = false;
    CHECK(r.mgr->submit_prompt("s", "again", nullptr, false, 3020).is_ok());
    CHECK(r.count(kGoOn) == 1 && r.snap().queue.size() == 1);
}

// A harness that opens its session first boots once for it, and a boot that fails is tried again.
void a_booting_harness_gets_it_after_its_open() {
    ServerRig r(Harness::Codex);
    const auto id_of = [&](const char* method) {
        for (auto it = r.written.rbegin(); it != r.written.rend(); ++it) {
            JsonValue v;
            if (parse_json(*it, v).is_ok() && v.get_str("method") == std::string(method) && v.get("id"))
                return v.get("id")->dump();
        }
        return std::string("-1");
    };
    const auto out = [&](const std::string& line, std::uint64_t now) {
        r.host.enqueue_stdout_all(line);
        return r.mgr->poll_session("s", 0, now).is_ok();
    };
    CHECK(r.mgr->submit_prompt("s", "queued", nullptr, false, 2000).is_ok());  // its driver boots: the prompt waits
    CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 1);
    CHECK(r.start_server(3000));
    first_poll(r, 3000);
    const int tries = r.refusing.tries;
    CHECK(r.mgr->poll_session("s", 0, 3001).is_ok());
    CHECK(r.refusing.tries == tries + 1 && r.snap().open_turn == 0);
    r.host.exit_all(1);
    for (std::uint64_t t = 3002; t < 3010; ++t) (void)r.mgr->poll_session("s", 0, t);
    // A harness that would not start is tried again after the recovery's wait, 5 s (recovery.h).
    CHECK(r.refusing.tries == tries + 1 && r.snap().queue.size() == 1 && r.snap().driver_down);
    CHECK(r.mgr->poll_session("s", 0, 3002 + 4999).is_ok() && r.refusing.tries == tries + 1);
    CHECK(r.mgr->poll_session("s", 0, 3002 + 5000).is_ok() && r.refusing.tries == tries + 2);
    CHECK(out(R"({"id":)" + id_of("initialize") + R"(,"result":{}})", 8011));
    CHECK(out(R"({"id":)" + id_of("account/read") +
                  R"(,"result":{"account":{"type":"chatgpt","email":"person@example.com","planType":"plus"}}})", 8011));
    CHECK(out(R"({"id":)" + id_of("thread/start") + R"(,"result":{"thread":{"id":"th"}}})", 8012));
    CHECK(r.snap().open_turn != 0 && r.snap().queue.empty() && r.count("queued") == 1);
    CHECK(r.refusing.tries == tries + 2);
}

}  // namespace

int main() {
    a_cut_turn_goes_on_then_what_waited();
    background_work_is_told_to_go_on();
    told_once_over_two_restarts();
    a_stopped_ai_stays_stopped();
    a_credits_hold_is_waited_out();
    a_credits_hold_keeps_the_persons_queue();
    a_stop_of_the_whole_ai_holds_every_tab();
    failed_starts_stop_at_three();
    a_booting_harness_gets_it_after_its_open();
    std::printf("app_drivers_owed_work: %d checks passed\n", g_checks);
    return 0;
}
