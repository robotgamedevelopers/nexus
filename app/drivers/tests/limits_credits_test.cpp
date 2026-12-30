// Usage limits as in v1.0.80 (roadmap 2.8, t-sp-limits-credits), stated against v2's real DriverSessionManager and
// HarnessAdapter. One case per v1 case; each names the v1.0.80 lines that do it and the v1 test that pins it. No
// product change comes with these tests: a case v2 does not meet yet is registered as expected to fail
// (limits_credits.cmake, with its reason), and turns red the day it passes, so its mark is taken off then.
//
// v1.0.80, in short (src/server/credits.h, supervisor.cpp, drivers.cpp; src/sync/hub.cpp):
//  - Out of credits: a turn's usage limit with no account left to rotate to (Supervisor::rotationExhausted). Only a
//    turn's limit makes it; a usage reading (a quota line) never does, and never lifts it.
//  - Held: out with a reset time still ahead, or a provider's stated wait (Credits::holds). Then nothing but the
//    person's own prompt goes to the account: another AI's message and a wake wait for the reset. With no reset time
//    nothing is held: a prompt or a wake is the check (credits.h:18).
//  - The person's prompt is never held and never refused for credits, down or not, fallback credits or not
//    (supervisor.cpp:867, 927-932). It does not lift the out either: only an answered turn does.
//  - Back: a turn of this session or of another session on the account answered with no error (markTurnAnswered,
//    Hub::reportAnswered), an account switch, or a usage lookup that says available on the whole snapshot (any window
//    used up and no credits beyond is out; hub.cpp:4044-4060). The reset time passing lifts the hold and sends what
//    waited, but the out stays until a turn answers (credits.h:91-94).
//  - A restart (the person's stop then a fresh driver) leaves the credits as they were (supervisor.cpp:1064-1136).
//  - An admin start is refused while out, fallback credits or not (Supervisor::adminStartable,
//    supervisor.cpp:999-1004). Fallback credits answer only the admin start's 0% check (hub.cpp:5490-5506).
//
// Mock processes only: no real time, no sockets, no network. Time is an argument (seconds below, as v1's
// supervisor_test wall). Linked against nexus_app_drivers as shipped; every AI here is admin, so a Mock driver starts.
#include "adapters.h"
#include "protocol.h"
#include "sessions.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace {

using namespace nexus::app::drivers;
namespace st = nexus::app::store;

constexpr std::uint64_t kT0 = 1796090000;      // seconds: v1's supervisor_test wall
constexpr std::uint64_t kReset = kT0 + 400;    // the reset time the harness gave
constexpr std::uint64_t ms(std::uint64_t seconds) { return seconds * 1000; }

const char* g_case = "";
bool g_v1_failed = false;        // a check of v1's behaviour failed that its case does not expect to fail today
bool g_expected_failed = false;  // the one check a marked case fails today (V1_EXPECTED) failed

// A step every case depends on that is not the behaviour under test: if it fails the test is broken, whatever the
// case's mark, so it aborts (no LIMITS line is printed, and an expected-fail mark cannot turn that green).
[[noreturn]] void setup_failed(const char* expr, int line) {
    std::fprintf(stderr, "LIMITS %s SETUP FAILED at line %d: %s\n", g_case, line, expr);
    std::abort();
}
#define SETUP(x)                                    \
    do {                                            \
        if (!(x)) setup_failed(#x, __LINE__);       \
    } while (0)

// v1's behaviour: the first that does not hold ends the case, and the case fails whatever its mark.
#define V1(x)                                                                                    \
    do {                                                                                         \
        if (!(x)) {                                                                              \
            g_v1_failed = true;                                                                  \
            std::printf("LIMITS %s unexpected v1 check failed at line %d: %s\n", g_case, __LINE__, #x); \
            return;                                                                              \
        }                                                                                        \
    } while (0)

// The one check a case marked in limits_credits.cmake fails on v2 today (the one its reason names). Only its failure
// makes the case print `LIMITS <case> V1-NOT-MET`, the line the mark passes on; it ends the case there. A broken rig
// helper fails an earlier V1() instead and stays red.
#define V1_EXPECTED(x)                                                                           \
    do {                                                                                         \
        if (!(x)) {                                                                              \
            g_expected_failed = true;                                                            \
            std::printf("LIMITS %s expected check failed at line %d: %s\n", g_case, __LINE__, #x); \
            return;                                                                              \
        }                                                                                        \
    } while (0)

Status pass_through_wall(const SessionConfig&, const HarnessLaunchOptions&, std::vector<std::string>&,
                         std::vector<int>&) {
    return Status::ok();
}

struct Rig {
    st::MemFs mem;
    std::unique_ptr<st::Store> store;
    MockProcessHost host;
    std::vector<std::string> written;   // every line written to any mock driver
    std::unique_ptr<DriverSessionManager> mgr;

    Rig() {
        host.set_reply_handler([this](std::string_view line) {
            written.emplace_back(line);
            return std::vector<std::string>{};
        });
        SETUP(st::Store::open(mem, "limits", st::OpenOptions{}, store).is_ok());
        SETUP(DriverSessionManager::open(*store, host, "srv1", "/srv", mgr).is_ok());
        mgr->set_wall_wrapper(pass_through_wall);
        mgr->set_admin_authority([](const std::string&) { return true; });
    }

    SessionConfig add(const char* id, const char* account = "acct", bool fallback = false) {
        SessionConfig cfg;
        cfg.session_id = id;
        cfg.ai_name = id;
        cfg.harness = Harness::Mock;
        cfg.account = account;
        cfg.account_has_fallback = fallback;
        cfg.binary = "/bin/driver";
        SETUP(mgr->create_or_update_session(cfg).is_ok());
        SETUP(mgr->start_driver(id).is_ok());
        return cfg;
    }

    const SessionSnapshot& snap(const char* id) const {
        const SessionSnapshot* s = mgr->session(id);
        SETUP(s != nullptr);
        return *s;
    }

    // What the driver says, then the manager reads it (every live mock driver gets the line; a line for a turn a
    // session does not have open is ignored by that session).
    void say(const proto::DriverMessage& m) { host.enqueue_stdout_all(proto::encode_driver_message(m)); }
    void poll(const char* id, std::uint64_t now_s) { SETUP(mgr->poll_session(id, 0, ms(now_s)).is_ok()); }

    bool reached_driver(std::string_view text) const {
        for (const auto& w : written) {
            if (w.find(text) != std::string::npos) return true;
        }
        return false;
    }

    std::size_t times(std::string_view text) const {
        std::size_t n = 0;
        for (const auto& w : written) n += w.find(text) != std::string::npos ? 1u : 0u;
        return n;
    }

    // The person's prompt: the turn it opened (0 when it waits in the queue), or nothing when it was refused.
    std::optional<std::uint64_t> person(const char* id, const char* text, std::uint64_t now_s) {
        std::uint64_t turn = 0;
        if (!mgr->submit_prompt(id, text, &turn, false, ms(now_s)).is_ok()) return std::nullopt;
        return turn;
    }

    // The person's first prompt, which every case needs open before the driver can report a limit on it.
    std::uint64_t first_turn(const char* id, std::uint64_t now_s) {
        const auto turn = person(id, "work", now_s);
        SETUP(turn.has_value() && *turn != 0);
        return *turn;
    }

    void limit(const char* id, std::uint64_t turn, std::optional<std::uint64_t> reset_at, std::uint64_t now_s) {
        proto::Error e;
        e.cause = "usage limit reached";
        e.fix = "wait";
        e.turn = turn;
        e.code = proto::ErrorCode::UsageLimit;
        e.resets_at = reset_at;
        say(e);
        poll(id, now_s);
        SETUP(snap(id).open_turn == 0);
    }

    // Nothing but the person's own prompt goes to the account (v1 Supervisor::creditsHeld): the gate the engine's bus
    // delivery and the manager's own wakes read.
    bool held(const char* id, std::uint64_t now_s) const {
        const SessionSnapshot& s = snap(id);
        return !s.credits.can_auto_send(ms(now_s), s.config.harness, s.config.account_has_fallback);
    }

    // Another AI's message, delivered as the engine's bus delivery does it. This is a copy of the gate in
    // app/engine/engine.cpp EngineBusWakeSink::deliver, not that code: the class is private to engine.cpp, and the
    // engine needs a whole store and bus to drive. In its order: stopped by the person, or the person's own prompt
    // first in the queue, waits; a down driver is refused; a held one waits; into an open turn it steers (`steer`,
    // the bus's turn-open steer) or waits; else the manager's submit_prompt as peer. The steer is the manager's own
    // steer_open_turn, which holds for credits as well. True when it reached the driver.
    bool bus_delivers(const char* id, const char* text, std::uint64_t now_s, bool steer = false) {
        const SessionSnapshot& s = snap(id);
        if (s.stopped_by_person ||
            (s.open_turn == 0 && !s.queue.empty() && !s.queue.front().is_peer && !s.queue.front().is_wake))
            return false;
        if (!s.driver_alive || s.driver_down) return false;
        if (held(id, now_s)) return false;
        if (s.open_turn != 0) {
            return steer && mgr->steer_open_turn(id, text, /*person=*/false, nullptr, ms(now_s)).is_ok() &&
                   reached_driver(text);
        }
        std::uint64_t turn = 0;
        return mgr->submit_prompt(id, text, &turn, true, ms(now_s)).is_ok() && turn != 0 && reached_driver(text);
    }

    // The turn now open answered with text and ended well: the check that brings the credits back.
    void answer(const char* id, std::uint64_t now_s) {
        const std::uint64_t turn = snap(id).open_turn;
        SETUP(turn != 0);
        say(proto::Text{turn, "done"});
        proto::Done d;
        d.turn = turn;
        d.outcome = proto::Outcome::Ok;
        say(d);
        poll(id, now_s);
    }
};

// Every message one adapter makes of `lines` (one native line each), in order. feed_vendor_line gives each line's
// messages afresh, so they are gathered here.
std::vector<proto::DriverMessage> adapter_events(Harness harness, const std::vector<std::string>& lines,
                                                 std::uint64_t turn) {
    HarnessAdapter adapter(harness);
    std::vector<proto::DriverMessage> all;
    for (const auto& line : lines) {
        std::vector<proto::DriverMessage> events;
        SETUP(adapter.feed_vendor_line(line, turn, events, ms(kT0)).is_ok());
        all.insert(all.end(), events.begin(), events.end());
    }
    return all;
}

std::vector<proto::DriverMessage> codex_events(const std::vector<std::string>& lines, std::uint64_t turn) {
    return adapter_events(Harness::Codex, lines, turn);
}

std::string codex_rate_limits(const char* primary, const char* secondary, const char* credits) {
    std::string out = R"({"method":"account/rateLimits/updated","params":{"rateLimits":{"limitId":"codex","primary":)";
    out += primary;
    out += R"(,"secondary":)";
    out += secondary;
    if (credits != nullptr) {
        out += R"(,"credits":)";
        out += credits;
    }
    out += "}}}";
    return out;
}

// ---- Held: out with a reset time ahead. ----

// v1: drivers.cpp:1268-1278 (Drivers::preparePrompt), hub.cpp:2101-2103 (Hub::holdReason), supervisor.cpp:867.
// v1 test: supervisor_test.cpp testCreditsHeld ("A prompt of the server's: not taken"), testCreditsAtStart.
void held_peer_waits_for_reset() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    V1(r.snap("ada").credits.out());
    V1(r.held("ada", kT0 + 2));
    V1(!r.bus_delivers("ada", "from bo", kT0 + 2));
    V1(!r.reached_driver("from bo"));
}

// v1: supervisor.cpp:1489-1497 (a harness Wake kept in heldWake_ while held).
// v1 test: supervisor_test.cpp testCreditsResetAutoWake part 2, testCreditsHeld ("A wake: kept during outHeld()").
void held_wake_waits_for_reset() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    V1(r.held("ada", kT0 + 2));   // held by the credits, not only by the down driver
    r.say(proto::Wake{"2 sub-agents finished."});
    r.poll("ada", kT0 + 2);
    V1(!r.reached_driver("2 sub-agents finished."));
    V1(r.snap("ada").open_turn == 0);
}

// v1: supervisor.cpp:867 (only !person is refused) and 927-932 (the person's prompt clears held_ and starts the
// driver); credits.h:61-62 (only an answered turn clears the out).
// v1 test: supervisor_test.cpp testCreditsAtStart ("The person's own prompt goes: the driver starts"),
// testCreditsHeld ("The person's own prompt is the check, held or not").
void held_person_prompt_goes() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    // What the limit cut goes first (28 December 2026; v1 let it go), and the prompt behind it.
    V1(r.person("ada", "check", kT0 + 2).has_value());
    V1_EXPECTED(r.snap("ada").open_turn != 0);
    V1(r.times("work") == 2 && !r.reached_driver("check"));
    // Sent, the request lifts nothing: still out, still held for everyone else, until a turn answers.
    V1(r.snap("ada").credits.out());
    V1(r.snap("ada").credits.reset_at() == kReset);
    V1(r.held("ada", kT0 + 3));
}

// v1: credits.h:38-50 (Credits::limitReported: a later report with no time keeps the time already known).
// v1 test: supervisor_test.cpp testCreditsKept.
void reset_kept_by_check_without_time() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    V1(r.person("ada", "check", kT0 + 2).has_value());
    V1_EXPECTED(r.snap("ada").open_turn != 0);
    r.limit("ada", r.snap("ada").open_turn, std::nullopt, kT0 + 3);
    V1(r.snap("ada").credits.out());
    V1(r.snap("ada").credits.reset_at() == kReset);
    V1(r.held("ada", kT0 + 4));
}

// v1: supervisor.cpp:766-777 (liftCreditsHold lifts the hold, not the out), credits.h:91-94 (resetExpired).
// v1 test: supervisor_test.cpp testCreditsResetAutoWake part 1 ("bubble stays until Done(Ok)"), testCreditsHeld
// ("The reset time comes: the hold lifts").
void reset_lifts_hold_bubble_stays() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    SETUP(r.held("ada", kReset - 1));
    (void)r.mgr->check_reset_auto_wakes(ms(kReset));
    V1(!r.held("ada", kReset));
    V1_EXPECTED(r.snap("ada").credits.out());
    // A turn that answers is the check: then the credits are back.
    if (r.snap("ada").open_turn == 0) {
        const auto turn = r.person("ada", "check", kReset + 1);
        V1(turn.has_value() && *turn != 0);
    }
    r.answer("ada", kReset + 2);
    V1(!r.snap("ada").credits.out());
}

// v1: supervisor.cpp:1964-1974 (tick sends the kept wake once the reset has come).
// v1 test: supervisor_test.cpp testCreditsResetAutoWake part 2 (the turn written at the reset is the kept wake).
void kept_wake_goes_at_reset() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    r.say(proto::Wake{"2 sub-agents finished."});
    r.poll("ada", kT0 + 2);
    SETUP(!r.reached_driver("2 sub-agents finished."));
    (void)r.mgr->check_reset_auto_wakes(ms(kReset));
    r.poll("ada", kReset);
    // The request the limit cut is the turn at the reset, and the harness gives it what it held (28 December 2026).
    V1_EXPECTED(r.snap("ada").open_turn != 0);
    V1(r.times("work") == 2 && !r.snap("ada").open_turn_is_wake);
}

// v1: hub.cpp:2108+ (deliverHeld) and supervisor.cpp:1959-1990 (tick): what waited goes once the reset has come.
// v1 test: tests/store/durable_test.cpp test_native_bus_held; supervisor_test.cpp testCreditsHeld.
void held_peer_goes_after_reset() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    V1(!r.bus_delivers("ada", "from bo", kReset - 1));
    (void)r.mgr->check_reset_auto_wakes(ms(kReset));
    // Whatever turn the reset opened ends first; the message then goes (a bounded number of tries).
    bool delivered = false;
    for (int i = 0; i < 3 && !delivered; ++i) {
        if (r.snap("ada").open_turn != 0) r.answer("ada", kReset + 1 + static_cast<std::uint64_t>(i));
        delivered = r.bus_delivers("ada", "from bo", kReset + 1 + static_cast<std::uint64_t>(i));
    }
    V1(delivered);
}

// v1: supervisor.cpp:2403 (a turn of the harness's own wake has no return summary, which stays for the next), also when the
// wake was kept through the hold.
void kept_wake_leaves_the_summary() {
    Rig r;
    r.add("ada");
    int given = 0;
    r.mgr->set_return_summary([](const std::string&) { return std::string("SUMMARY\n\n"); },
                              [&](const std::string&, const std::string&) { ++given; });
    r.first_turn("ada", kT0);
    r.answer("ada", kT0 + 1);
    r.limit("ada", 0, kReset, kT0 + 1);  // it cut no request, which would go before the wake
    const int before = given;
    r.say(proto::Wake{"kept sub-agent results"});
    r.poll("ada", kT0 + 2);
    (void)r.mgr->check_reset_auto_wakes(ms(kReset));
    r.poll("ada", kReset);
    V1(r.reached_driver("kept sub-agent results"));
    V1(!r.reached_driver("SUMMARY\\n\\nkept sub-agent results") && given == before);
    r.answer("ada", kReset + 1);
    V1(r.person("ada", "mine", kReset + 2).has_value());
    V1(r.reached_driver("SUMMARY\\n\\nmine") && given == before + 1);
}

// v1: supervisor.cpp:867 (the person's prompt is never held), 1489-1497 (a wake kept through the hold is not in the
// line the person's prompt joins) and 2441-2444 (writeNext: a turn written settles the kept wake).
// v1 test: supervisor_test.cpp testCreditsAtStart ("The person's own prompt goes"), testCreditsResetAutoWake part 2.
void person_prompt_goes_past_held_wake() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    r.say(proto::Wake{"kept sub-agent results"});
    r.poll("ada", kT0 + 2);
    SETUP(!r.reached_driver("kept sub-agent results"));
    V1(r.person("ada", "mine", kT0 + 3).has_value());
    V1(r.snap("ada").open_turn != 0);
    r.answer("ada", kT0 + 3);
    V1(r.reached_driver("mine"));
    // The person's turn took the kept wake with it: it never goes after, nor at the reset.
    r.answer("ada", kT0 + 4);
    (void)r.mgr->check_reset_auto_wakes(ms(kReset));
    r.poll("ada", kReset);
    if (r.snap("ada").open_turn != 0) r.answer("ada", kReset + 1);
    V1(!r.reached_driver("kept sub-agent results"));
}

// v1: supervisor.cpp:549-552 (rotationExhausted arms the limit's wake only with a reset time ahead) and
// credits.h:15-18. A limit with no reset time leaves no wake owed, fallback credits or not; one with a reset ahead
// owes the wake for that reset, and it goes then whatever became of the fallback credits.
// v1 test: supervisor_test.cpp testCreditsHeld (no reset time: nothing held), testCreditsResetAutoWake part 1.
void limit_wake_owed_only_with_a_reset() {
    {
        Rig r;
        r.add("ada", "acct", /*fallback=*/true);
        r.limit("ada", r.first_turn("ada", kT0), std::nullopt, kT0 + 1);
        V1(!r.snap("ada").wake_pending);
    }
    Rig r;
    SessionConfig cfg = r.add("ada", "acct", /*fallback=*/true);
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    V1(r.snap("ada").queue.size() == 1 && r.snap("ada").queue.front().unfinished);     // the request itself is owed
    cfg.account_has_fallback = false;
    SETUP(r.mgr->create_or_update_session(cfg).is_ok());
    (void)r.mgr->check_reset_auto_wakes(ms(kReset));
    V1(r.snap("ada").open_turn != 0);
    V1(!r.snap("ada").wake_pending);
}

// v1: supervisor.cpp:933-938 (the person's prompt takes the limit's wake's place: limitWake_ goes) and 2441-2444
// (any turn written settles the wakes owed).
// v1 test: supervisor_test.cpp testCreditsResetAutoWake part 1 (the go-on is the limit's own, sent at the reset only
// while armed), testCreditsAtStart ("The person's own prompt goes ... !held()").
void person_prompt_drops_the_limit_go_on() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    V1(r.person("ada", "mine", kT0 + 2).has_value());
    V1(r.snap("ada").open_turn != 0 && !r.snap("ada").wake_pending && r.times("work") == 2);
    // Both turns end in an error that is no limit: still out and held, and nothing is owed for the reset.
    for (const std::uint64_t at : {kT0 + 3, kT0 + 4}) {
        proto::Done failed;
        failed.turn = r.snap("ada").open_turn;
        SETUP(failed.turn != 0);
        failed.outcome = proto::Outcome::Error;
        r.say(failed);
        r.poll("ada", at);
    }
    SETUP(r.snap("ada").open_turn == 0 && r.snap("ada").credits.out() && r.reached_driver("mine"));
    const std::size_t written = r.written.size();
    (void)r.mgr->check_reset_auto_wakes(ms(kReset));
    r.poll("ada", kReset);
    V1(r.snap("ada").open_turn == 0);
    V1(r.written.size() == written);
}

// v1: drivers.cpp:1268-1277 (Drivers::preparePrompt refuses a send that is not the person's while held, before it
// would steer it into an open turn) and supervisor.cpp:867. The person's check turn opens while held; another AI's
// message neither steers into it nor reaches the driver.
// v1 test: supervisor_test.cpp testCreditsHeld ("A prompt of the server's: not taken").
void held_peer_steer_waits_for_reset() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    SETUP(r.person("ada", "check", kT0 + 2).has_value() && r.snap("ada").open_turn != 0);
    V1(r.held("ada", kT0 + 3));
    V1(!r.mgr->steer_open_turn("ada", "from bo", /*person=*/false, nullptr, ms(kT0 + 3)).is_ok());
    V1(!r.bus_delivers("ada", "from bo", kT0 + 3, /*steer=*/true));
    V1(!r.reached_driver("from bo"));
    // The person's own steer still goes into the turn.
    V1(r.mgr->steer_open_turn("ada", "and mine", /*person=*/true, nullptr, ms(kT0 + 3)).is_ok());
    V1(r.reached_driver("and mine"));
    // After the reset, the same steer goes.
    V1(r.bus_delivers("ada", "from bo", kReset + 1, /*steer=*/true));
}

// v1: supervisor.cpp:660-676 (Supervisor::setAccount: with the credits out, a hold the limit put on starting lifts,
// unless it is a sign-in's; the limit's own wake goes; nothing is sent from there).
// v1 test: supervisor_test.cpp testCreditsSwitch.
void account_switch_lifts_hold() {
    Rig r;
    SessionConfig cfg = r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    SETUP(r.snap("ada").driver_down && r.snap("ada").queue.size() == 1);
    const std::size_t written = r.written.size();
    cfg.account = "other";
    SETUP(r.mgr->create_or_update_session(cfg).is_ok());
    V1(!r.snap("ada").credits.out());
    V1(!r.snap("ada").driver_down);
    V1(!r.snap("ada").wake_pending);
    V1(!r.held("ada", kT0 + 2));
    V1(r.snap("ada").open_turn == 0 && r.written.size() == written);
    // What the limit cut goes on there, once (28 December 2026), and nothing more at the old account's reset time.
    r.poll("ada", kT0 + 3);
    r.poll("ada", kT0 + 4);
    V1(r.snap("ada").open_turn != 0 && r.times("work") >= 2);
    r.answer("ada", kT0 + 5);
    const std::size_t after = r.written.size();
    (void)r.mgr->check_reset_auto_wakes(ms(kReset));
    r.poll("ada", kReset);
    V1(r.snap("ada").open_turn == 0 && r.written.size() == after);
}

// v1: supervisor.cpp:549 and 1967-1978 (lastWokeResetAt_: a reset time wakes once; the same reset time reported again
// arms nothing and lifts nothing again).
// v1 test: supervisor_test.cpp testCreditsResetAutoWake part 1 ("Same resetAt returned again ... anti-spin").
void same_reset_wakes_once() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    const auto woke = r.mgr->check_reset_auto_wakes(ms(kReset));
    V1(woke.size() == 1);
    const std::uint64_t go_on = r.snap("ada").open_turn;
    V1(go_on != 0);
    // The go-on meets the same limit again, with the same reset time: still out, nothing owed.
    r.limit("ada", go_on, kReset, kReset + 1);
    V1(r.snap("ada").credits.out());
    V1(!r.snap("ada").wake_pending);
    const std::size_t written = r.written.size();
    bool again = true;
    V1(r.mgr->check_session_credit_reset("ada", ms(kReset + 5), again).is_ok());
    V1(!again);
    V1(r.mgr->check_reset_auto_wakes(ms(kReset + 6)).empty());
    V1(r.snap("ada").open_turn == 0);
    V1(r.written.size() == written);
}

// v1: supervisor.cpp:1408-1414 (limitInterrupted_ is set only while Working) and 549 (the limit's wake is armed only
// for awaiting or interrupted work). A limit reported with no turn open holds the start but owes no go-on.
// v1 test: supervisor_test.cpp testCreditsAtStart (out at start: held, no wake owed).
void limit_without_turn_owes_no_go_on() {
    Rig r;
    r.add("ada");
    r.first_turn("ada", kT0);
    r.answer("ada", kT0 + 1);
    SETUP(r.snap("ada").open_turn == 0 && !r.snap("ada").credits.out());
    r.limit("ada", 0, kReset, kT0 + 2);
    SETUP(r.snap("ada").credits.out());
    V1(r.held("ada", kT0 + 3));
    V1(!r.snap("ada").wake_pending);
    const std::size_t written = r.written.size();
    (void)r.mgr->check_reset_auto_wakes(ms(kReset));
    r.poll("ada", kReset);
    V1(r.snap("ada").open_turn == 0);
    V1(r.written.size() == written);
}

// ---- No reset time: nothing is held, each prompt or wake is the check. ----

// v1: credits.h:15-18 and 88-90 (heldOut needs a reset time), supervisor.cpp:867 and 545-548.
// v1 test: supervisor_test.cpp testCreditsHeld ("No reset time: nothing is held, and a prompt of the server's is the
// check").
void no_reset_peer_is_the_check() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), std::nullopt, kT0 + 1);
    V1(r.snap("ada").credits.out());
    V1(r.snap("ada").credits.reset_at() == 0);
    V1(!r.held("ada", kT0 + 2));
    // The message is what may have changed: what the limit cut is the check, and the message goes behind it.
    std::uint64_t turn = 0;
    V1(r.mgr->submit_prompt("ada", "from bo", &turn, true, ms(kT0 + 2)).is_ok());
    V1_EXPECTED(r.snap("ada").open_turn != 0);
    V1(r.times("work") == 2 && !r.reached_driver("from bo"));
    r.answer("ada", kT0 + 3);
    V1(r.reached_driver("from bo"));
}

// v1: supervisor.cpp:1489-1497 (a Wake is kept only while creditsHeld()), credits.h:18.
// v1 test: supervisor_test.cpp testCreditsHeld ("No reset time: nothing is held").
void no_reset_wake_is_the_check() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), std::nullopt, kT0 + 1);
    r.say(proto::Wake{"Sub-agents finished."});
    r.poll("ada", kT0 + 2);
    // Not a check since 28 December 2026: what the limit cut waits for the person, an account, the reset or new mail.
    V1_EXPECTED(r.snap("ada").open_turn == 0 && r.times("work") == 1);
}

// v1: supervisor.cpp:867 and 927-932; drivers.cpp:1204-1206 (Drivers::send, person=true).
// v1 test: supervisor_test.cpp testCreditsHeld ("The person's own prompt is the check, held or not").
void no_reset_person_prompt_goes() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), std::nullopt, kT0 + 1);
    V1(r.person("ada", "check", kT0 + 2).has_value());
    V1_EXPECTED(r.snap("ada").open_turn != 0);
    r.answer("ada", kT0 + 3);
    V1(r.reached_driver("check"));
}

// ---- What lifts the out, and what never does. ----

// v1: drivers.cpp:3321-3323 and 3359-3361 (answeredOn, accountCreditsAvailable), supervisor.cpp:565-593
// (creditsAvailable), hub.cpp:4075-4085 (reportAnswered).
// v1 test: supervisor_test.cpp testOutOfCredits ("a sibling creditsAvailable clears it"); drivers_functional.cpp
// outOfCredits.
void answer_on_account_lifts_sibling() {
    Rig r;
    r.add("ada", "acct");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    SETUP(r.snap("ada").credits.out());
    r.add("bo", "acct");
    const auto turn = r.person("bo", "bo's work", kT0 + 2);
    SETUP(turn.has_value() && *turn != 0);
    r.say(proto::Text{*turn, "answered"});
    r.poll("bo", kT0 + 3);
    V1(!r.snap("ada").credits.out());
    V1(!r.held("ada", kT0 + 3));
}

// v1: supervisor.cpp:1299-1306 (a quota line is recorded, nothing else), credits.h:61-70 (only an answered turn, an
// account switch or the hub's lookup verdict brings the credits back).
// v1 test: supervisor_test.cpp testOutOfCredits (the out clears on an answered turn or a sibling's, nothing else).
void quota_reading_never_lifts_out() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    proto::Quota q;
    q.minutes = 300;
    q.used_percent = 30;
    r.say(q);
    r.poll("ada", kT0 + 2);
    V1_EXPECTED(r.snap("ada").credits.out());
    V1(r.snap("ada").credits.reset_at() == kReset);
    V1(r.held("ada", kT0 + 3));
}

// v1: supervisor.cpp:527-554 (out only from rotationExhausted, after a turn's usage limit) and 1299-1306.
// v1 test: supervisor_test.cpp testOutOfCredits ("not out until rotation is exhausted").
void quota_at_100_is_not_out() {
    Rig r;
    r.add("ada");
    proto::Quota q;
    q.minutes = 300;
    q.used_percent = 100;
    q.resets_at = kReset;
    r.say(q);
    r.poll("ada", kT0 + 1);
    V1_EXPECTED(!r.snap("ada").credits.out());
    V1(!r.held("ada", kT0 + 2));
}

// v1: hub.cpp:4044-4060 (Hub::usageLooked: any window at 100% with no credits beyond is Out, whatever the others
// say), and supervisor.cpp:1299-1306 (a driver's quota line alone lifts nothing).
// v1 test: tests/sync/credit_checks_test.cpp hub_switch_to_an_out_account_shows_its_bubble.
void codex_snapshot_one_window_out_stays_out() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    const auto events = codex_events(
        {codex_rate_limits(R"({"windowDurationMins":300,"usedPercent":100,"resetsAt":1796090400})",
                           R"({"windowDurationMins":10080,"usedPercent":30,"resetsAt":1796500000})", nullptr)},
        0);
    SETUP(events.size() == 2);
    for (const auto& e : events) r.say(e);
    r.poll("ada", kT0 + 2);
    V1_EXPECTED(r.snap("ada").credits.out());
    V1(r.held("ada", kT0 + 3));
}

// v1: a Codex rate-limit snapshot read in the turn is a quota reading, recorded and nothing more, credits beyond or not
// (drivers/rpc/nexus_rpc/backends.py:698-711 codex_quota writes quota lines; supervisor.cpp:1299-1306 records them;
// drivers.cpp:3336-3339 Hub::reportQuota). Only the hub's own usage lookup decides on the whole snapshot
// (Hub::usageLooked, hub.cpp:4044-4062), and none runs here.
// v1 test: supervisor_test.cpp testOutOfCredits (the out clears on an answered turn or a sibling's, nothing else).
void codex_snapshot_with_credits_never_lifts_out() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    const auto events = codex_events(
        {codex_rate_limits(R"({"windowDurationMins":300,"usedPercent":100,"resetsAt":1796090400})",
                           R"({"windowDurationMins":10080,"usedPercent":50,"resetsAt":1796500000})",
                           R"({"hasCredits":true,"unlimited":false})")},
        0);
    SETUP(!events.empty());
    for (const auto& e : events) r.say(e);
    r.poll("ada", kT0 + 2);
    V1_EXPECTED(r.snap("ada").credits.out());
    V1(r.snap("ada").credits.reset_at() == kReset);
}

// v1: supervisor.cpp:1064-1136 (blankSlate leaves credits_ as it was), drivers.cpp:3029-3133 (adminRestart, the
// person's stop then a fresh driver).
// v1 test: supervisor_test.cpp testStopDropsWakes (the stop drops the kept wakes; the out and its reset stay).
void restart_keeps_the_hold() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    std::string answer;
    SETUP(r.mgr->restart_driver("ada", ms(kT0 + 2), &answer).is_ok());
    r.poll("ada", kT0 + 2);
    V1(r.snap("ada").credits.out());
    V1(r.snap("ada").credits.reset_at() == kReset);
    V1(r.held("ada", kT0 + 3));
    V1(!r.bus_delivers("ada", "from bo", kT0 + 3));
    V1(r.snap("ada").open_turn == 0);
}

// ---- Rate limit: a stated wait holds others, never the person. ----

// v1: credits.h:72-79 (throttled) and 110-112 (waits, holds), supervisor.cpp:1419-1421.
// v1 test: supervisor_test.cpp testThrottleHeld.
void throttle_holds_others_not_person() {
    Rig r;
    r.add("ada");
    const std::uint64_t first = r.first_turn("ada", kT0);
    proto::Error e;
    e.cause = "rate limited";
    e.turn = first;
    e.code = proto::ErrorCode::RateLimit;
    e.resets_at = kT0 + 60;
    r.say(e);
    r.poll("ada", kT0 + 1);
    SETUP(r.snap("ada").open_turn == 0);
    V1(!r.snap("ada").credits.out());
    V1(!r.bus_delivers("ada", "from bo", kT0 + 2));
    const auto turn = r.person("ada", "mine", kT0 + 3);
    V1(turn.has_value() && *turn != 0);
    V1(r.reached_driver("mine"));
    r.answer("ada", kT0 + 4);
    V1(r.snap("ada").credits.wait_until() == 0);
    V1(r.bus_delivers("ada", "from cy", kT0 + 5));
}

// v1: server/credits.h:64-70 (available: another session's answer keeps a stated wait), supervisor.cpp:565-600.
void answer_leaves_a_siblings_stated_wait() {
    Rig r;
    r.add("ada");
    proto::Error e;
    e.cause = "rate limited";
    e.turn = r.first_turn("ada", kT0);
    e.code = proto::ErrorCode::RateLimit;
    e.resets_at = kT0 + 60;
    r.say(e);
    r.poll("ada", kT0 + 1);
    SETUP(r.held("ada", kT0 + 2));
    r.add("bo");
    (void)r.first_turn("bo", kT0 + 3);
    r.answer("bo", kT0 + 4);
    V1(r.snap("ada").credits.wait_until() == kT0 + 60);
    V1(!r.bus_delivers("ada", "from cy", kT0 + 5));
    V1(r.bus_delivers("ada", "from di", kT0 + 61));
}

// v1: sync/hub.cpp:4033-4059 (usageLooked: the verdict), server.cpp:2656-2660 (accountCreditsAvailable on Available), and
// sync/credit_checks.h (one that is out holds nothing by itself).
// v1 test: tests/sync/credit_checks_test.cpp:351-399 and 439-451.
void usage_with_room_lifts_the_account() {
    using Models = std::vector<proto::Quota>;
    const auto model = [](unsigned used) {
        proto::Quota q;
        q.minutes = 300;
        q.used_percent = used;
        q.model = "gemini-4-carbon";
        return q;
    };
    struct Case { int week, fable, hours; bool beyond; Models models; bool lifts; };
    const Case cases[] = {
        {40, 100, 12, false, {}, true},     // Fable alone used up is no limit of the account's
        {40, -1, 100, false, {}, false},   {100, -1, 30, false, {}, false}, {-1, -1, -1, false, {}, false},
        {-1, 100, -1, false, {}, false},   {100, -1, 100, true, {}, true},    // it runs on past what is included
        {-1, -1, -1, false, {model(100)}, false}, {-1, -1, -1, false, {model(100), model(20)}, true},
    };
    for (const Case& c : cases) {
        Rig r;
        r.add("ada");
        r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
        r.add("bo", "other");
        SETUP(r.held("ada", kT0 + 2) && r.times("work") == 1);
        V1(r.mgr->usage_looked_up("acct", c.week, c.fable, c.hours, ms(kT0 + 3), c.beyond, c.models).is_ok());
        V1(r.snap("ada").credits.out() == !c.lifts);
        V1(r.held("ada", kT0 + 4) == !c.lifts);
        // What the limit cut goes on at once, and only then.
        r.poll("ada", kT0 + 4);
        V1((r.snap("ada").open_turn != 0) == c.lifts);
        V1(r.times("work") == (c.lifts ? 2u : 1u));
    }
    // With no limit hit, a reading that is used up holds nobody.
    Rig r;
    r.add("ada");
    V1(r.mgr->usage_looked_up("acct", 100, -1, 100, ms(kT0)).is_ok());
    V1(!r.held("ada", kT0 + 1) && !r.snap("ada").credits.out());
}

// ---- Fallback credits, down drivers and the admin start. ----

// v1: hub.cpp:5490-5506 (accountHasFallbackCredits is read only by zeroQuotaWindow), credits.h:88-112 (the hold reads
// no fallback), supervisor.cpp:527-554.
// v1 test: tests/server/notes_test.cpp adminStartZeroQuota (fallback credits answer the 0% check, nothing else).
void limit_with_fallback_is_out() {
    Rig r;
    r.add("ada", "acct", /*fallback=*/true);
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    V1_EXPECTED(r.snap("ada").credits.out());
    V1(r.snap("ada").credits.reset_at() == kReset);
    V1(r.held("ada", kT0 + 2));
}

// The known disagreement (sessions.cpp:1605-1607 and AppDrivers.tla OpenHumanTurn say fallback credits lift the gate;
// sessions.cpp:1617 refuses either way). v1.0.80 answers neither: the person's prompt is never gated by credits, so
// with the driver down, out of credits and fallback credits on, it starts the driver and opens its turn.
// v1: supervisor.cpp:867, 927-932 and 2172-2174 (advance -> startDriver); drivers.cpp:1204-1206.
// v1 test: supervisor_test.cpp testCreditsAtStart (out at start, the person's prompt gives Kind::Start).
void down_out_fallback_person_prompt_goes() {
    Rig r;
    SessionConfig cfg = r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    SETUP(r.mgr->handle_driver_crash("ada", "driver killed").is_ok());
    cfg.account_has_fallback = true;
    SETUP(r.mgr->create_or_update_session(cfg).is_ok());
    SETUP(r.snap("ada").driver_down && r.snap("ada").credits.out());
    const std::size_t spawned = r.host.spawned_specs().size();
    V1(r.person("ada", "hello", kT0 + 2).has_value());
    V1_EXPECTED(r.snap("ada").open_turn != 0);
    V1(r.host.spawned_specs().size() == spawned + 1);
    r.answer("ada", kT0 + 3);
    V1(r.reached_driver("hello"));
}

// The same disagreement, the admin's side: v1.0.80 refuses an admin start while out, fallback credits or not.
// v1: supervisor.cpp:999-1004 (adminStartable: !credits_.out()), drivers.cpp:2972-2979 and 3006-3013.
// v1 test: tests/server/notes_test.cpp adminStartZeroQuota (the 0% check), supervisor_test.cpp testCreditsAtStart.
void admin_start_refused_while_out() {
    Rig r;
    SessionConfig cfg = r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    SETUP(r.mgr->handle_driver_crash("ada", "driver killed").is_ok());
    const std::size_t spawned = r.host.spawned_specs().size();
    const Status first = r.mgr->admin_start("ada", true, ms(kT0 + 2));
    V1(!first.is_ok() && first.message().find("out of credits") != std::string::npos);
    cfg.account_has_fallback = true;
    SETUP(r.mgr->create_or_update_session(cfg).is_ok());
    const Status second = r.mgr->admin_start("ada", true, ms(kT0 + 3));
    V1(!second.is_ok() && second.message().find("out of credits") != std::string::npos);
    V1(r.host.spawned_specs().size() == spawned);
    V1(r.snap("ada").driver_down);
    V1(r.snap("ada").open_turn == 0);
}

// v1: supervisor.cpp:738-751 (shownActivity: out is no break; Down only for a break besides the credits).
// v1 test: supervisor_test.cpp testCreditsAtStart ("the bubble is the one status: no red"), testCreditsCursor.
void out_shows_idle_not_down() {
    Rig r;
    r.add("ada");
    r.limit("ada", r.first_turn("ada", kT0), kReset, kT0 + 1);
    V1(r.mgr->shown_activity("ada", ms(kT0 + 2)) == SessionActivity::Idle);
    Rig none;
    none.add("ada");
    none.limit("ada", none.first_turn("ada", kT0), std::nullopt, kT0 + 1);
    V1(none.mgr->shown_activity("ada", ms(kT0 + 2)) == SessionActivity::Idle);
}

// ---- How a provider reports it. ----

// v1: drivers/rpc/nexus_rpc/backends.py:698-711 (codex_quota: the latest resetsAt of the windows used up) and
// drivers/rpc/nexus_rpc/driver.py:1880-1886 (the usage-limit line carries it).
// v1 test: drivers/rpc/test_driver.py test_out_of_credits_resets_at_only_as_the_harness_said (the codex cases).
void codex_limit_reset_from_snapshot() {
    const std::string failed =
        R"({"method":"turn/completed","params":{"threadId":"provider-session","turn":{"id":"t","status":"failed",)"
        R"("error":{"codexErrorInfo":"usageLimitExceeded"}}}})";
    const std::string limits =
        codex_rate_limits(R"({"windowDurationMins":300,"usedPercent":100,"resetsAt":1796090400})",
                          R"({"windowDurationMins":10080,"usedPercent":64,"resetsAt":1796500000})", nullptr);
    const auto error_of = [](const std::vector<proto::DriverMessage>& events) -> const proto::Error* {
        const proto::Error* found = nullptr;
        for (const auto& e : events) {
            if (const auto* er = std::get_if<proto::Error>(&e)) found = er;
        }
        return found;
    };
    // The failure alone: a usage limit, no reset time (none is made up).
    const auto alone = codex_events({failed}, 1);
    const proto::Error* bare = error_of(alone);
    V1(bare != nullptr && bare->code == proto::ErrorCode::UsageLimit);
    V1(!bare->resets_at.has_value());
    // The older form, with no typed code, says it in the words it opens with; words elsewhere are no limit (backends.py
    // turn_quota). An overload or a throttle is one to wait for (turn_throttle).
    const auto fails = [&](const std::string& error) {
        const auto events = codex_events({R"({"method":"turn/completed","params":{"threadId":"provider-session","turn":{"id":"t","status":"failed","error":)" +
                                          error + "}}}"}, 1);
        const proto::Error* e = error_of(events);
        return e != nullptr ? e->code : proto::ErrorCode::NoCredential;
    };
    V1(fails(R"({"message":"You've hit your usage limit. Upgrade to Pro"})") == proto::ErrorCode::UsageLimit);
    V1(fails(R"({"message":"You've hit your usage limit \n"})") == proto::ErrorCode::UsageLimit);
    V1(fails(R"({"message":"the tool said: you've hit your usage limit"})") == proto::ErrorCode::Harness);
    V1(fails(R"({"message":"You've hit your usage limit.","codexErrorInfo":"badRequest"})") == proto::ErrorCode::Harness);
    V1(fails(R"({"message":"busy","codexErrorInfo":"serverOverloaded"})") == proto::ErrorCode::RateLimit);
    V1(fails(R"({"message":"busy","codexErrorInfo":{"responseTooManyFailedAttempts":{"httpStatusCode":429}}})") == proto::ErrorCode::RateLimit);
    // The usage the turn read first: the used-up window's reset time, not the other window's.
    const auto read = codex_events({limits, failed}, 1);
    const proto::Error* timed = error_of(read);
    V1(timed != nullptr && timed->code == proto::ErrorCode::UsageLimit);
    V1_EXPECTED(timed->resets_at.has_value() && *timed->resets_at == 1796090400);
}

// v1: drivers/claude/src/driver.ts:2263-2286 ("Only turn failures consume this observation") and 2508-2529 (the
// limit is the failed turn's, with the rejected window's reset time).
// v1 test: drivers/claude/test/unit/driver.test.ts "the usage limit fails the turn with its cause; the driver goes
// on", and the paid extra usage cases (a rejected window with overage in use, the turn ends well).
void claude_rejected_event_alone_is_no_limit() {
    const auto events = adapter_events(
        Harness::Claude,
        {R"({"type":"rate_limit_event","rate_limit_info":{"status":"rejected",)"
         R"("rateLimitType":"five_hour","resetsAt":1796090400,"utilization":1}})",
         R"({"type":"result","subtype":"success","is_error":false,"result":"done"})"},
        7);
    bool error = false;
    bool done_ok = false;
    for (const auto& e : events) {
        error = error || std::holds_alternative<proto::Error>(e);
        if (const auto* d = std::get_if<proto::Done>(&e)) done_ok = done_ok || d->outcome == proto::Outcome::Ok;
    }
    V1_EXPECTED(!error);
    V1(done_ok);
}

struct Case {
    const char* name;
    void (*run)();
};

const Case kCases[] = {
    {"held_peer_waits_for_reset", held_peer_waits_for_reset},
    {"held_wake_waits_for_reset", held_wake_waits_for_reset},
    {"held_person_prompt_goes", held_person_prompt_goes},
    {"reset_kept_by_check_without_time", reset_kept_by_check_without_time},
    {"reset_lifts_hold_bubble_stays", reset_lifts_hold_bubble_stays},
    {"kept_wake_goes_at_reset", kept_wake_goes_at_reset},
    {"kept_wake_leaves_the_summary", kept_wake_leaves_the_summary},
    {"held_peer_goes_after_reset", held_peer_goes_after_reset},
    {"person_prompt_goes_past_held_wake", person_prompt_goes_past_held_wake},
    {"limit_wake_owed_only_with_a_reset", limit_wake_owed_only_with_a_reset},
    {"person_prompt_drops_the_limit_go_on", person_prompt_drops_the_limit_go_on},
    {"held_peer_steer_waits_for_reset", held_peer_steer_waits_for_reset},
    {"account_switch_lifts_hold", account_switch_lifts_hold},
    {"same_reset_wakes_once", same_reset_wakes_once},
    {"limit_without_turn_owes_no_go_on", limit_without_turn_owes_no_go_on},
    {"no_reset_peer_is_the_check", no_reset_peer_is_the_check},
    {"no_reset_wake_is_the_check", no_reset_wake_is_the_check},
    {"no_reset_person_prompt_goes", no_reset_person_prompt_goes},
    {"answer_on_account_lifts_sibling", answer_on_account_lifts_sibling},
    {"answer_leaves_a_siblings_stated_wait", answer_leaves_a_siblings_stated_wait},
    {"usage_with_room_lifts_the_account", usage_with_room_lifts_the_account},
    {"quota_reading_never_lifts_out", quota_reading_never_lifts_out},
    {"quota_at_100_is_not_out", quota_at_100_is_not_out},
    {"codex_snapshot_one_window_out_stays_out", codex_snapshot_one_window_out_stays_out},
    {"codex_snapshot_with_credits_never_lifts_out", codex_snapshot_with_credits_never_lifts_out},
    {"restart_keeps_the_hold", restart_keeps_the_hold},
    {"throttle_holds_others_not_person", throttle_holds_others_not_person},
    {"limit_with_fallback_is_out", limit_with_fallback_is_out},
    {"down_out_fallback_person_prompt_goes", down_out_fallback_person_prompt_goes},
    {"admin_start_refused_while_out", admin_start_refused_while_out},
    {"out_shows_idle_not_down", out_shows_idle_not_down},
    {"codex_limit_reset_from_snapshot", codex_limit_reset_from_snapshot},
    {"claude_rejected_event_alone_is_no_limit", claude_rejected_event_alone_is_no_limit},
};

} // namespace

// One case per run: `limits_credits_test <case>` prints, as its last line, `LIMITS <case> V1-MET` (exit 0),
// `LIMITS <case> V1-NOT-MET` (exit 1: its V1_EXPECTED check failed) or `LIMITS <case> BROKEN` (exit 1: any other check
// failed). `--list` prints the names.
int main(int argc, char** argv) {
    if (argc == 2 && std::strcmp(argv[1], "--list") == 0) {
        for (const auto& c : kCases) std::printf("%s\n", c.name);
        return 0;
    }
    if (argc != 2) {
        std::fprintf(stderr, "usage: limits_credits_test <case> | --list\n");
        return 2;
    }
    for (const auto& c : kCases) {
        if (std::strcmp(argv[1], c.name) != 0) continue;
        g_case = c.name;
        c.run();
        // V1-NOT-MET only when the expected check, and nothing before it, failed: the line a mark passes on.
        const char* end = g_v1_failed ? "BROKEN" : g_expected_failed ? "V1-NOT-MET" : "V1-MET";
        std::printf("LIMITS %s %s\n", c.name, end);
        std::fflush(stdout);
        return (g_v1_failed || g_expected_failed) ? 1 : 0;
    }
    std::fprintf(stderr, "no case named %s\n", argv[1]);
    return 2;
}
