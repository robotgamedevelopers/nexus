// Unit tests of a session's status in the status vocabulary (src/sync/program_status.h, Hub::setStatus): the server
// prefers the driver's typed report, keeps what it worked out before where there is none, holds done until a window
// views the session, and never shows a state it does not know as idle (the driver protocol skips such a report before
// it reaches here: tests/driver/protocol_test.cpp status). Glenn, 2026-12-05: "Let's learn what we can from rex and
// incorporate its good ideas". Logic only: no clock, no process.

#include <cstdio>
#include <string>

#include "sync/actions.h"
#include "sync/hub.h"
#include "sync/program_status.h"
#include "sync/sessions.h"

namespace {

using namespace nexus;
using namespace nexus::sync;
using driver::BlockedKind;
using driver::StatusState;

int failures = 0;

#define CHECK(cond)                                                                       \
    do {                                                                                  \
        if (!(cond)) {                                                                    \
            std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
            ++failures;                                                                   \
        }                                                                                 \
    } while (0)

ProgramStatus blocked(BlockedKind kind, std::string msg, std::uint64_t resetsAt = 0) {
    return ProgramStatus{StatusState::Blocked, kind, std::move(msg), resetsAt};
}

// What the server worked out before drivers reported, mapped onto the vocabulary, with no report.
void server_derived_without_a_report() {
    const StatusFacts none;
    CHECK(resolveStatus(Activity::Idle, {}, none, false) == ProgramStatus{});
    CHECK(resolveStatus(Activity::Busy, {}, none, false).state == StatusState::Working);
    CHECK(resolveStatus(Activity::Working, {}, none, false).state == StatusState::Working);
    CHECK(resolveStatus(Activity::Idle, {}, none, true).state == StatusState::Done);
    // Down: a sign-in is auth, anything else an error, each with the reason the server holds (never one invented).
    StatusFacts out;
    out.signedOut = true;
    out.downWhy = "its account one needs a sign-in, which only the person can give";
    CHECK(resolveStatus(Activity::Down, {}, out, false) == blocked(BlockedKind::Auth, out.downWhy));
    StatusFacts crashed;
    crashed.downWhy = "its driver failed: exited with status 1";
    CHECK(resolveStatus(Activity::Down, {}, crashed, true) == blocked(BlockedKind::Error, crashed.downWhy));
    // Out of credits: credits, with the account and the reset time the window's bubble shows today.
    const Credits credits{true, 1796005393, "one@example.test"};
    CHECK(resolveStatus(Activity::Idle, credits, none, false) ==
        blocked(BlockedKind::Credits, "Out of credits on one@example.test", 1796005393));
    CHECK(resolveStatus(Activity::Idle, Credits{true, 0, ""}, none, false) == blocked(BlockedKind::Credits, "Out of credits"));
}

// The driver's typed report is preferred: a blocked report says what the session waits on even while the server would
// say working or idle; a working report shows working with its message.
void typed_report_is_preferred() {
    StatusFacts f;
    f.reported = blocked(BlockedKind::Permission, "Bash wants to run make");
    CHECK(resolveStatus(Activity::Busy, {}, f, false) == *f.reported);
    CHECK(resolveStatus(Activity::Idle, {}, f, true) == *f.reported);
    // A refusal in the harness's own words is the error shown, not the server's general one.
    f.reported = blocked(BlockedKind::Error, "Grok refused the prompt: Internal error");
    f.downWhy = "its last turn ended in an error: Grok failed";
    CHECK(resolveStatus(Activity::Down, {}, f, false) == *f.reported);
    f = {};
    f.reported = ProgramStatus{StatusState::Working, BlockedKind::None, "background build", 0};
    CHECK(resolveStatus(Activity::Idle, {}, f, true) ==
        (ProgramStatus{StatusState::Working, BlockedKind::None, "background build", 0}));
    // An idle or done report never hides work the server knows runs (a turn open, a prompt about to go).
    f.reported = ProgramStatus{StatusState::Idle};
    CHECK(resolveStatus(Activity::Busy, {}, f, false).state == StatusState::Working);
    f.reported = ProgramStatus{StatusState::Done};
    CHECK(resolveStatus(Activity::Busy, {}, f, false).state == StatusState::Working);
    // Credits are the server's, as the bubble is: its account and reset win over the report's words.
    f.reported = blocked(BlockedKind::Credits, "usage limit", 0);
    CHECK(resolveStatus(Activity::Idle, Credits{true, 7, "two@example.test"}, f, false) ==
        blocked(BlockedKind::Credits, "Out of credits on two@example.test", 7));
}

void status_line_for_who() {
    CHECK(statusLine(ProgramStatus{}) == "idle");
    CHECK(statusLine(ProgramStatus{StatusState::Done}) == "done");
    CHECK(statusLine(ProgramStatus{StatusState::Working, BlockedKind::None, "tests", 0}) == "working: tests");
    CHECK(statusLine(blocked(BlockedKind::Auth, "signed out")) == "blocked (auth): signed out");
}

SessionId ensureOne(Hub& hub, const std::string& ai) {
    Action a;
    a.kind = ActionKind::Ensure;
    a.aiName = ai;
    hub.apply(a);
    return hub.state().first(ai)->id;
}

Action viewOf(std::uint64_t num, SessionId session) {
    Action a;
    a.num = num;
    a.kind = ActionKind::View;
    a.session = session;
    return a;
}

// The hub: done holds until a window views the session, then is idle; a turn finishing while a window views it is
// never done; work again clears it; the window's state carries what the hub resolved.
void hub_holds_done_until_seen() {
    MemoryStore store;
    Hub hub(store);
    const SessionId ada = ensureOne(hub, "ada");
    const SessionId bo = ensureOne(hub, "bo");
    // No status at all reads as a state no session has, so a check against any real one fails.
    const auto status = [&](SessionId id) {
        return hub.state().find(id)->status.value_or(ProgramStatus{StatusState::Blocked, BlockedKind::None, "no status", 0});
    };
    CHECK(status(ada) == ProgramStatus{});
    CHECK(hub.setActivity(ada, Activity::Busy));
    CHECK(status(ada).state == StatusState::Working);
    CHECK(hub.setActivity(ada, Activity::Idle));
    StatusFacts f;
    f.finished = 1;
    CHECK(hub.setStatus(ada, f));
    CHECK(status(ada).state == StatusState::Done);
    CHECK(!hub.setStatus(ada, f));                        // the same facts again change nothing
    // Another window's view of bo does not see ada.
    std::string why;
    CHECK(hub.apply(viewOf(1, bo), &why, "studio"));
    CHECK(status(ada).state == StatusState::Done);
    // Viewing ada: idle, on every window.
    CHECK(hub.apply(viewOf(2, ada), &why, "studio"));
    CHECK(status(ada) == ProgramStatus{});
    CHECK(hub.stateFor({}, "macbook").find(ada)->status == ProgramStatus{});
    // A turn that finishes while the studio views ada is seen as it ends: idle, never done.
    CHECK(hub.setActivity(ada, Activity::Busy));
    CHECK(hub.setActivity(ada, Activity::Idle));
    f.finished = 2;
    CHECK(hub.setStatus(ada, f));
    CHECK(status(ada) == ProgramStatus{});
    // bo's driver says done while nobody views bo (the studio moved to ada): done until seen; work again clears it.
    StatusFacts g;
    g.reported = ProgramStatus{StatusState::Done};
    CHECK(hub.setStatus(bo, g));
    CHECK(status(bo).state == StatusState::Done);
    CHECK(hub.setActivity(bo, Activity::Busy));
    CHECK(status(bo).state == StatusState::Working);
    CHECK(hub.setActivity(bo, Activity::Idle));
    CHECK(status(bo) == ProgramStatus{});
    // A blocked report shows, and goes when the facts go (the supervisor cleared it at a new turn).
    g.reported = blocked(BlockedKind::Auth, "Codex's login cannot be used");
    CHECK(hub.setStatus(bo, g));
    CHECK(status(bo) == *g.reported);
    CHECK(hub.setStatus(bo, StatusFacts{}));
    CHECK(status(bo) == ProgramStatus{});
}

// The wire (schema/Nexus.schema SessionChange.status): each state rides to a window as it is, a change of it alone is a
// diff, and a session with no status reads as none, never idle.
void wire_carries_the_status() {
    for (const ProgramStatus& st : {ProgramStatus{}, ProgramStatus{StatusState::Working, BlockedKind::None, "tests", 0},
             ProgramStatus{StatusState::Done}, blocked(BlockedKind::Auth, "signed out"),
             blocked(BlockedKind::Permission, "Bash"), blocked(BlockedKind::Question, "Which branch?"),
             blocked(BlockedKind::Credits, "Out of credits on one@example.test", 1796005393),
             blocked(BlockedKind::Error, "Grok refused the prompt: Internal error")}) {
        auto view = std::make_shared<SessionView>();
        view->id = 4;
        view->info.aiName = "ada";
        view->status = st;
        Sessions server({view});
        Sessions window;
        window.apply_string(server.init_diff());
        CHECK(window.find(4) != nullptr && window.find(4)->status == st);
        CHECK(window == server);
    }
    auto none = std::make_shared<SessionView>();
    none->id = 5;
    none->info.aiName = "bo";
    Sessions older({none});
    Sessions window;
    window.apply_string(older.init_diff());
    CHECK(window.find(5) != nullptr && !window.find(5)->status.has_value());
    // Only the status changed: the diff carries it.
    auto done = std::make_shared<SessionView>(*none);
    done->status = ProgramStatus{StatusState::Done};
    Sessions next({done});
    const std::string diff = next.diff_from(older);
    CHECK(!diff.empty());
    window.apply_string(diff);
    CHECK(window.find(5)->status == ProgramStatus{StatusState::Done});
}

} // namespace

int main() {
    server_derived_without_a_report();
    typed_report_is_preferred();
    status_line_for_who();
    hub_holds_done_until_seen();
    wire_carries_the_status();
    if (failures != 0) {
        std::fprintf(stderr, "%d check(s) failed\n", failures);
        return 1;
    }
    std::printf("program_status_test: ok\n");
    return 0;
}
