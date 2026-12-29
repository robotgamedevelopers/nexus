// What a server's restart leaves owed starts by itself (v1.0.80 src/server/supervisor.cpp:171-215, 2172-2175 and
// src/server/drivers.cpp:1099-1175): cut work is told to go on, queued prompts go, each once; a stopped AI stays
// stopped; a hold is waited out. The walk (owed_work_walk.cpp) covers the orders; this states each case once.
#include "owed_work_rig.h"

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <random>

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

// Seed 16: the new prompt lifts the stop while the cancelled turn still reports children.
// A prompt in another tab lifts the same stop without queuing anything here.
void a_cancelled_turn_stays_cancelled(bool other_tab, bool shutdown) {
    ServerRig r(Harness::Mock);
    CHECK(r.ok);
    CHECK(r.mgr->submit_prompt("s", "cancel this turn", nullptr, false, 2000).is_ok());
    CHECK(r.mgr->blank_slate("s").is_ok());
    if (other_tab) CHECK(r.mgr->end_stop_by_person("s", 2001).is_ok());
    else CHECK(r.mgr->submit_prompt("s", "replacement prompt", nullptr, false, 2001).is_ok());
    proto::ChildAgents ca;
    ca.count = 1;
    ca.labels.push_back("audit");
    CHECK(r.say(ca, 2002));
    CHECK(!r.snap().stopped_by_person && r.snap().child_count == 1);
    CHECK(r.snap().open_turn != 0 && r.snap().stopped_open_turn == r.snap().open_turn);
    if (shutdown) r.mgr->shutdown();
    CHECK(r.start_server(3000));
    CHECK(r.snap().queue.size() == (other_tab ? 0u : 1u));
    if (!other_tab) CHECK(r.snap().queue.front().text == "replacement prompt");
    first_poll(r, 3000);
    CHECK(r.mgr->poll_session("s", 0, 3001).is_ok());
    CHECK(r.count(kGoOn) == 0 && r.count("replacement prompt") == (other_tab ? 0u : 1u));
    CHECK(r.snap().queue.empty());
}

// A stopped turn can finish before its last child reports count zero. A prompt
// in another tab lifts the stop without asking this tab to resume that child.
enum class LaterWork { None, Foreground, NewChild, Overlap, CancelledWake };
void a_cancelled_child_outlives_its_turn(bool shutdown, LaterWork later) {
    ServerRig r(Harness::Mock);
    CHECK(r.ok);
    std::uint64_t turn = 0;
    CHECK(r.mgr->submit_prompt("s", "start an agent", &turn, false, 2000).is_ok());
    proto::ChildAgents ca;
    ca.count = 1;
    ca.labels.push_back("audit");
    CHECK(r.say(ca, 2001));
    CHECK(r.mgr->blank_slate("s").is_ok());
    proto::Done stopped;
    stopped.turn = turn;
    stopped.outcome = proto::Outcome::Stopped;
    CHECK(r.say(stopped, 2002));
    CHECK(r.snap().open_turn == 0 && r.snap().child_count == 1);
    CHECK(r.mgr->end_stop_by_person("s", 2003).is_ok());
    CHECK(!r.snap().stopped_by_person && r.snap().queue.empty());
    if (later == LaterWork::CancelledWake) {
        // The final report belongs to the children stopped with the old turn.
        CHECK(r.say(proto::ChildAgents{0, {}, true, {}, {}}, 2004));
        CHECK(r.snap().child_count == 0 && !r.snap().wake_pending && r.snap().held_wake.empty());
        CHECK(r.snap().open_turn == 0 && r.snap().queue.empty());
    } else if (later == LaterWork::Foreground) {
        CHECK(r.mgr->submit_prompt("s", "new foreground work", &turn, false, 2004).is_ok());
        CHECK(r.snap().open_turn != 0 && r.snap().child_count == 1);
    } else if (later == LaterWork::Overlap) {
        // The new turn starts a child before the cancelled one has retired.
        CHECK(r.mgr->submit_prompt("s", "new work", &turn, false, 2004).is_ok());
        CHECK(r.say(proto::ChildAgents{2, {"audit", "review"}, false, {}, {}}, 2005));
        CHECK(r.say(proto::ChildAgents{1, {"review"}, false, {}, {}}, 2006));
        CHECK(r.say(done(turn), 2007));
        CHECK(r.snap().open_turn == 0 && r.snap().child_count == 1);
    } else if (later == LaterWork::NewChild) {
        CHECK(r.say(proto::ChildAgents{}, 2004));
        CHECK(r.mgr->submit_prompt("s", "different work", &turn, false, 2005).is_ok());
        CHECK(r.say(ca, 2006) && r.say(done(turn), 2007));
        CHECK(r.snap().open_turn == 0 && r.snap().child_count == 1);
    }
    if (shutdown) r.mgr->shutdown();
    CHECK(r.start_server(3000));
    const bool resume = later != LaterWork::None && later != LaterWork::CancelledWake;
    CHECK(r.snap().queue.size() == (resume ? 1u : 0u));
    first_poll(r, 3000);
    CHECK(r.mgr->poll_session("s", 0, 3001).is_ok());
    CHECK(r.count(kGoOn) == (resume ? 1u : 0u));
    CHECK((r.snap().open_turn != 0) == resume && r.snap().queue.empty());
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
    // The request the limit cut is what goes on, and no "go on" beside it (28 December 2026).
    CHECK(r.snap().open_turn != 0 && !r.snap().open_turn_is_wake && r.count(kGoOn) == 0);
    CHECK(r.count("Continue the unfinished request below") == 1);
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
    CHECK(r.snap().open_turn == 0 && r.snap().queue.size() == 2);    // what the limit cut, then this
    CHECK(r.start_server(3000));
    const int tries = r.refusing.tries;
    for (std::uint64_t t = 3000; t < 3010; ++t) CHECK(r.mgr->poll_session("s", 0, t).is_ok());
    CHECK(r.refusing.tries == tries && r.count("the waiting one") == 0 && r.snap().queue.size() == 2);
    bool woke = false;
    CHECK(r.mgr->check_session_credit_reset("s", 4'000'000, woke).is_ok());
    for (std::uint64_t t = 4'000'000; t < 4'000'005; ++t) CHECK(r.mgr->poll_session("s", 0, t).is_ok());
    CHECK(r.say(done(r.snap().open_turn), 4'000'010));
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

// After a server's restart every start asks for the AI's definition first. A read that failed is tried again by itself,
// quietly and after the recovery's waits, and the third in a row is said and the last; a definition that is refused is said and tried once.
void a_definition_that_could_not_be_read_is_asked_again() {
    ServerRig r(Harness::Grok);
    const auto require = [&](bool on) {
        r.mgr->set_definition_required([on](const std::string&) { return on; });
        r.mgr->set_wall_wrapper([](const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>& argv,
                                   std::vector<int>&) {
            argv.insert(argv.begin(), {"/test/wall-exec", "--"});
            return Status::ok();
        });
    };
    const auto wait_of = [&] { return r.mgr->definition_wait("s"); };
    using Wait = DriverSessionManager::DefinitionWait;
    CommittedInstructionsResult def;
    def.prompt_text = "You are a made-up AI.";
    def.commit_sha = std::string(40, 'a');
    const auto land = [&](const Status& read, std::uint64_t now) {
        CHECK(wait_of() == Wait::Wanted);
        CHECK(r.mgr->take_wanted_definitions().size() == 1);
        const Status landed = r.mgr->definition_landed("s", read, def, now);
        if (read.is_ok() && !landed.is_ok()) std::fprintf(stderr, "not started: %s\n", landed.message().c_str());
        return landed;
    };
    const auto notices = [&](const char* words) {
        std::size_t n = 0;
        for (const auto& t : r.snap().transcript) n += t.text.find(words) != std::string::npos ? 1 : 0;
        return n;
    };
    const auto restart = [&](std::uint64_t now) {
        CHECK(r.start_server(now));
        require(true);
        first_poll(r, now);
        CHECK(r.mgr->poll_session("s", 0, now + 1).is_ok());
    };
    CHECK(r.ok);
    const auto home = std::filesystem::temp_directory_path() / ("nexus-owed-work-" + std::to_string(std::random_device{}()));
    SessionConfig cfg = r.snap().config;
    cfg.account_home = (home / "account").string();
    cfg.project_dir = (home / "work").string();
    std::filesystem::create_directories(cfg.project_dir);
    CHECK(r.mgr->create_or_update_session(cfg).is_ok());
    require(true);
    CHECK(r.mgr->submit_prompt("s", "queued", nullptr, false, 2000).is_ok());
    CHECK(r.snap().queue.size() == 1 && wait_of() == Wait::Wanted);

    // The registry is not up yet: the first read fails, the second lands, and the prompt goes by itself.
    restart(3000);
    const int tries = r.refusing.tries;
    CHECK(!land(Status::failed("the registry did not answer"), 3002).is_ok());
    CHECK(wait_of() == Wait::None && r.snap().failed_starts == 1 && notices("the registry did not answer") == 0);
    std::uint64_t now = 3003;
    const auto until_asked = [&](std::uint64_t end) {
        for (; now < end && wait_of() != Wait::Wanted; now += 1000) CHECK(r.mgr->poll_session("s", 0, now).is_ok());
    };
    until_asked(200'000);
    CHECK(land(Status::ok(), now).is_ok());
    CHECK(r.refusing.tries == tries + 1 && r.snap().driver_alive && !r.snap().driver_down);

    // Three in a row: held, said once, the prompt kept.
    CHECK(r.mgr->blank_slate("s").is_ok());
    CHECK(r.start_server(300'000));
    require(true);
    CHECK(r.mgr->submit_prompt("s", "kept", nullptr, false, 300'001).is_ok());
    restart(400'000);
    now = 400'002;
    for (int i = 0; i < 3; ++i) {
        until_asked(now + 200'000);
        CHECK(!land(Status::failed("the registry did not answer"), now).is_ok());
    }
    CHECK(r.snap().starts_held && r.snap().failed_starts == 3 && r.snap().queue.size() == 1);
    CHECK(notices("the registry did not answer") == 1 && notices("nexus stopped starting ada's driver") == 1);
    until_asked(now + 300'000);
    CHECK(wait_of() == Wait::None && r.snap().starts_held);

    // Refused: one try, said, and the prompt waits for the next one.
    restart(2'000'000);
    now = 2'000'002;
    CHECK(!land(Status::refused("ada is missing or disabled"), now).is_ok());
    until_asked(now + 300'000);
    CHECK(wait_of() == Wait::None && r.snap().queue.size() == 1 && notices("ada is missing or disabled") == 1);
    std::error_code ec;
    std::filesystem::remove_all(home, ec);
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
    for (bool shutdown : {false, true}) {
        a_cancelled_turn_stays_cancelled(false, shutdown);
        a_cancelled_turn_stays_cancelled(true, shutdown);
        for (auto later : {LaterWork::None, LaterWork::Foreground, LaterWork::NewChild,
                           LaterWork::Overlap, LaterWork::CancelledWake})
            a_cancelled_child_outlives_its_turn(shutdown, later);
    }
    a_credits_hold_is_waited_out();
    a_credits_hold_keeps_the_persons_queue();
    a_stop_of_the_whole_ai_holds_every_tab();
    failed_starts_stop_at_three();
    a_definition_that_could_not_be_read_is_asked_again();
    a_booting_harness_gets_it_after_its_open();
    std::printf("app_drivers_owed_work: %d checks passed\n", g_checks);
    return 0;
}
