// Friend and provider notices with the notify action (nexus_bus_status notify), ported from v1: the kinds by name
// (v1.0.69 #1340/#1342 split of stopped into stopped, turn-ended, session-broke and off-duty; human removed), the
// setting kept in the store, the old stopped carried once, the kinds v1 tells for provider changes (account, model,
// goal, compaction, restart), and the notes given at the start of the recipient's next turn. No clock, no sockets.
#include "bus.h"
#include "notify.h"

#include <cstdio>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

int g_checks = 0;
int g_failed = 0;

void check(bool cond, const char* msg) {
    ++g_checks;
    if (!cond) {
        ++g_failed;
        std::fprintf(stderr, "CHECK FAILED: %s\n", msg);
    }
}

bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

std::string joined(const std::vector<std::string>& notes) {
    std::string out;
    for (const auto& n : notes) out += n + "\n";
    return out;
}

class CaptureSink final : public WakeSink {
public:
    std::vector<WakeDeliveryRequest> delivered;
    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        delivered.push_back(req);
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn, "vt-1", {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedAccepted;
    }
};

FriendStatus friend_named(const std::string& name, const std::string& state) {
    FriendStatus f;
    f.name = name;
    f.state = state;
    f.least_left = 50;
    return f;
}

void test_kind_names() {
    std::printf("-- kind_names\n");
    check(notify_kind_list() ==
              "working, turn-ended, session-broke, off-duty, stopped, credits, credits-low, online, account, model, "
              "goal, compaction, ai-added, ai-removed, restart, delivery, wake-from-others, blocked",
          "the kinds are v1's, in v1's order");
    check(!kind_named("human").has_value(), "human is no kind any more");
    for (std::size_t i = 0; i < static_cast<std::size_t>(NoteKind::Count); ++i) {
        const auto k = static_cast<NoteKind>(i);
        check(kind_named(kind_name(k)) == k, "every kind name reads back as its kind");
    }
}

void test_notify_apply() {
    std::printf("-- notify_apply\n");
    BusState st;
    NotifyAnswer a = notify_apply(st, "emma", "notify");
    check(!a.changed && !a.refused && a.off == 0, "show changes nothing; every kind on by default");
    check(has(a.text, "Off: none."), "show says none off");

    a = notify_apply(st, "emma", "notify off working, turn-ended");
    check(a.changed && !a.refused, "off working, turn-ended is kept");
    check(a.off == (bit(NoteKind::Working) | bit(NoteKind::TurnEnded)), "both bits off");
    check(has(a.text, "Off: working, turn-ended."), "answer lists what is off");
    check(notify_off(st, "Emma") == a.off, "read back by name, any case");
    check(st.notify_carried, "a change carries the old settings first");

    a = notify_apply(st, "emma", "notify on working");
    check(a.off == bit(NoteKind::TurnEnded), "on working turns only working back on");

    const BusState before = st;
    a = notify_apply(st, "emma", "notify on human");
    check(a.refused && !a.changed, "notify on human is refused");
    check(has(a.text, "No kind named \"human\". The kinds: working, turn-ended,"), "refusal gives the kind list");
    check(st.notify_off == before.notify_off, "a refused action changes nothing");
    a = notify_apply(st, "emma", "notify off working,bogus");
    check(a.refused && notify_off(st, "emma") == bit(NoteKind::TurnEnded), "one unknown kind refuses the whole list");
    a = notify_apply(st, "emma", "notify sideways");
    check(a.refused, "a malformed notify is refused");

    a = notify_apply(st, "emma", "notify on turn-ended");
    check(a.off == 0 && st.notify_off.count("emma") == 0, "every kind back on leaves nothing kept");
}

void test_carry_old_stopped() {
    std::printf("-- carry_old_stopped\n");
    BusState st;
    st.notify_off["emma"] = {"stopped", "human", "credits"};
    st.notify_off["rowan"] = {"human"};
    const KindsOff want = bit(NoteKind::TurnEnded) | bit(NoteKind::SessionBroke) | bit(NoteKind::OffDuty) |
                          bit(NoteKind::Credits);
    check(notify_off(st, "emma") == want, "before the carry, an old stopped reads as what it meant then");
    check((notify_off(st, "emma") & bit(NoteKind::Stopped)) == 0, "the person's stop is on for it");

    // A change by another AI carries every AI's old settings once.
    NotifyAnswer a = notify_apply(st, "stella", "notify off goal");
    check(a.changed && st.notify_carried, "carried with the first change");
    check(notify_off(st, "emma") == want, "after the carry, the same reading");
    check(st.notify_off.count("rowan") == 0, "an AI that had only human off keeps nothing");
    check(st.notify_off["emma"].count("stopped") == 0 && st.notify_off["emma"].count("turn-ended") == 1,
          "the stored names were rewritten");

    // A stopped turned off after the carry is the person's stop, never carried again.
    a = notify_apply(st, "emma", "notify off stopped");
    check(!carry_notify_kinds(st), "the carry runs once per store");
    check((notify_off(st, "emma") & bit(NoteKind::Stopped)) != 0, "a later stopped is the person's stop");
}

void test_codec_keeps_settings() {
    std::printf("-- codec_keeps_settings\n");
    BusState st;
    st.server_guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";
    const std::string plain = encode_state(st);
    check(!has(plain, "NOFF") && !has(plain, "NCARRY"), "no notify settings: the encoding is as it was");
    (void)notify_apply(st, "emma", "notify off model,wake-from-others");
    BusState back;
    check(decode_state(encode_state(st), back).ok, "decodes");
    check(back.notify_carried && back.notify_off == st.notify_off, "the settings and the carry mark round trip");
    check(notify_off(back, "emma") == (bit(NoteKind::Model) | bit(NoteKind::WakeFromOthers)), "read back");
}

void test_changes_split_kinds() {
    std::printf("-- changes_split_kinds\n");
    const auto kinds_of = [](const std::vector<FriendEvent>& evs) {
        std::vector<NoteKind> out;
        for (const auto& e : evs) out.push_back(e.kind);
        return out;
    };
    FriendNotes fn;
    FriendStatus was = friend_named("stella", "working");
    FriendStatus now = was;

    now.state = "idle";
    auto evs = fn.changes({was}, {now});
    check(kinds_of(evs) == std::vector<NoteKind>{NoteKind::TurnEnded}, "working to idle is turn-ended");
    check(evs[0].flip && has(evs[0].line, "finished its turn"), "turn-ended is a flip with v1's line");

    now.state = "stopped";
    evs = fn.changes({was}, {now});
    check(kinds_of(evs) == std::vector<NoteKind>{NoteKind::Stopped}, "the person's stop is stopped, never turn-ended");
    evs = fn.changes({now}, {was});
    check(kinds_of(evs) == std::vector<NoteKind>{NoteKind::Stopped, NoteKind::Working},
          "prompted again: the stop's end, then working");

    now = was;
    now.state = "down";
    now.offline = "driver down since 2026-12-15T10:00:00Z: crash";
    evs = fn.changes({was}, {now});
    check(kinds_of(evs) == std::vector<NoteKind>{NoteKind::SessionBroke}, "a broken session is session-broke only");
    check(evs[0].immediate, "session-broke goes without delay");

    now = was;
    now.off_duty = true;
    evs = fn.changes({was}, {now});
    check(kinds_of(evs) == std::vector<NoteKind>{NoteKind::OffDuty}, "going off duty is off-duty");

    now = was;
    now.blocked = true;
    evs = fn.changes({was}, {now});
    check(kinds_of(evs) == std::vector<NoteKind>{NoteKind::Blocked}, "a prompt holding it is blocked");
    evs = fn.changes({now}, {was});
    check(kinds_of(evs) == std::vector<NoteKind>{NoteKind::Blocked} && has(evs[0].line, "past its prompt"),
          "past its prompt is blocked, not online");

    // Provider-side changes.
    was.account = "a@example.test";
    was.model = "opus";
    was.effort = "high";
    was.goal = "port notices";
    now = was;
    now.account = "b@example.test";
    now.model = "sonnet";
    now.goal = "";
    now.context_resets = 1;
    now.restarts_today = 1;
    evs = fn.changes({was}, {now});
    check(kinds_of(evs) == std::vector<NoteKind>{NoteKind::Account, NoteKind::Model, NoteKind::Goal,
                                                 NoteKind::Compaction, NoteKind::Restart},
          "account, model, goal, compaction and restart are each told");
    check(evs.size() == 5 && has(evs[1].line, "stella now runs sonnet.") && has(evs[2].line, "goal was cleared"),
          "with v1's lines");
}

void test_engine_notify_and_next_turn() {
    std::printf("-- engine_notify_and_next_turn\n");
    MemoryStoreBackend store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    CaptureSink sink;
    {
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
        for (const char* ai : {"emma", "rowan", "stella"}) check(bus.add_ai(ai).ok, "add ai");
        Status s;
        const std::string ans = bus.notify("emma", "notify off turn-ended", &s);
        check(s.ok && has(ans, "Off: turn-ended."), "engine keeps emma's setting");
        (void)bus.notify("emma", "notify off human", &s);
        check(!s.ok && s.code == "unknown_kind", "engine refuses an unknown kind");
    }
    // A fresh engine on the same store: the setting survived the restart.
    BusEngine bus(store, clock, scanner, sink);
    check(has(bus.notify("emma", "notify"), "Off: turn-ended."), "the setting survives a restart");
    std::uint64_t r1 = 0, e1 = 0;
    check(bus.open_session("rowan", r1).ok && bus.open_session("emma", e1).ok, "open sessions");

    const FriendStatus emma = friend_named("emma", "idle");
    const FriendStatus rowan = friend_named("rowan", "idle");
    FriendStatus stella = friend_named("stella", "working");
    bus.update_friends({emma, rowan, stella});
    stella.state = "idle";
    bus.update_friends({emma, rowan, stella});
    clock.advance(kCoalesceMs);
    check(bus.take_ready_friend_notes("emma").empty(), "emma turned turn-ended off: nothing held for it");

    // Rowan gets it, at the start of its next turn: riding on the next message given to it, never mid-turn.
    bus.on_driver_state(r1, DriverSessionState{true, true, 0, clock.now_ms(), false, true});
    const SendReceipt m = bus.send(SendRequest{e1, {}, "rowan", "hello", "next turn", {}, {}});
    check(m.status.ok, "send to rowan");
    sink.delivered.clear();
    (void)bus.dispatch_session(r1);
    bool mid_turn_note = false;
    for (const auto& d : sink.delivered) mid_turn_note |= has(d.prompt, "nexus friend status");
    check(!mid_turn_note, "no friend note into a turn that runs");
    bus.on_driver_state(r1, DriverSessionState{true, false, 0, clock.now_ms(), false, false});
    check(bus.send(SendRequest{e1, {}, "rowan", "again", "after the turn", {}, {}}).status.ok, "send again");
    sink.delivered.clear();
    (void)bus.dispatch_session(r1);
    std::string prompt;
    for (const auto& d : sink.delivered) prompt += d.prompt;
    check(has(prompt, "nexus friend status") && has(prompt, "stella finished its turn and is at rest."),
          "rowan's next turn opens with the turn-ended note");

    // Turning a kind off lets go of what is already held of it.
    stella.state = "working";
    bus.update_friends({emma, rowan, stella});
    (void)bus.notify("rowan", "notify off working");
    clock.advance(kCoalesceMs);
    check(bus.take_ready_friend_notes("rowan").empty(), "held working note let go when rowan turned working off");

    // wake-from-others kept in the store holds another AI's timed note.
    (void)bus.notify("rowan", "notify off wake-from-others");
    BusState st;
    check(bus.snapshot_checked(st).ok, "snapshot");
    const SessionEndpoint* rs = nullptr;
    for (const auto& ss : st.sessions) if (ss.id == r1) rs = &ss;
    check(rs != nullptr && has(compute_hold_reason(st, *rs, {}, clock.now_ms(), true, "emma"), "wake-from-others"),
          "a timed note from emma is held for rowan");
    check(rs != nullptr && compute_hold_reason(st, *rs, {}, clock.now_ms(), true, "rowan").empty(),
          "rowan's own timed note still wakes it");
}

void test_relied_on_overrides_mute() {
    std::printf("-- relied_on_overrides_mute\n");
    FriendNotes fn;
    FriendStatus a = friend_named("stella", "working");
    FriendStatus b = friend_named("emma", "idle");
    const auto off = [](const std::string&) { return bit(NoteKind::SessionBroke) | bit(NoteKind::TurnEnded); };
    const auto relies = [](const std::string& to, const std::string& about) { return to == "emma" && about == "stella"; };
    fn.observe(1000, {a, b}, {}, off, {}, relies);
    a.state = "idle";
    fn.observe(1001, {a, b}, {}, off, {}, relies);
    check(fn.held().count("emma") == 0, "a muted turn-ended is not held, even from a friend relied on");
    a.state = "down";
    a.offline = "driver down: crash";
    fn.observe(1002, {a, b}, {}, off, {}, relies);
    check(has(joined(fn.ready("emma", 1002)), "Stella offline (driver down)"),
          "a relied-on friend's broken session is told at once though session-broke is off");
}

void test_removed_and_blocked_lines() {
    std::printf("-- removed_and_blocked_lines\n");
    FriendNotes fn;
    FriendStatus ada = friend_named("ada", "idle");
    ada.children = {"c1"};
    const FriendStatus bo = friend_named("bo", "idle");
    const FriendStatus cy = friend_named("cy", "idle");
    const auto none = [](const std::string&) { return KindsOff{0}; };
    fn.observe(0, {ada, bo, cy}, {}, none);
    ada.blocked = true;
    fn.observe(1000, {ada, bo, cy}, {}, none);
    check(joined(fn.ready("bo", 1000)) == "Your friends since your last turn:\n- Ada is waiting on a prompt; 1 child running.\n",
          "blocked reads as v1: is waiting on a prompt");
    fn.given("bo", 1000);
    fn.observe(2000, {bo, cy}, {}, none);
    check(joined(fn.ready("bo", 2000 + kCoalesceMs)) == "Your friends since your last turn:\n- ada was removed from this nexus.\n",
          "ai-removed reads as v1");
    fn.given("bo", 2000 + kCoalesceMs);
    fn.returned(3000, "bo", "cy");
    fn.observe(3000, {bo}, {}, none);
    check(joined(fn.ready("bo", 3000 + kCoalesceMs)) ==
              "Your friends since your last turn:\n- cy was removed from this nexus. 1 of your messages to it was "
              "returned: a restart cut the turn they were given in, so cy may never have read them "
              "(nexus_bus_status delivery <id> says RETURNED for each).\n",
          "a removal with mail returned is one ai-removed line, as v1");
}

void test_returned_gated_by_ai_removed() {
    std::printf("-- returned_gated_by_ai_removed\n");
    MemoryStoreBackend store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    NullWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
    for (const char* ai : {"emma", "rowan", "cy"}) check(bus.add_ai(ai).ok, "add ai");
    std::uint64_t e1 = 0, r1 = 0;
    check(bus.open_session("emma", e1).ok && bus.open_session("rowan", r1).ok, "open sessions");
    (void)bus.notify("emma", "notify off ai-removed");
    check(bus.send(SendRequest{e1, {}, "cy", "a", "to cy", {}, {}}).status.ok, "emma to cy");
    check(bus.send(SendRequest{r1, {}, "cy", "b", "to cy", {}, {}}).status.ok, "rowan to cy");
    check(bus.remove_ai("cy").ok, "remove cy");
    clock.advance(kCoalesceMs);
    check(bus.take_ready_friend_notes("emma").empty(), "emma turned ai-removed off: no returned note");
    check(has(joined(bus.take_ready_friend_notes("rowan")), "cy was removed from this nexus. 1 of your messages"),
          "rowan is told its message was returned");
}

} // namespace

int main() {
    test_removed_and_blocked_lines();
    test_returned_gated_by_ai_removed();
    test_kind_names();
    test_notify_apply();
    test_carry_old_stopped();
    test_codec_keeps_settings();
    test_changes_split_kinds();
    test_engine_notify_and_next_turn();
    test_relied_on_overrides_mute();
    std::printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
