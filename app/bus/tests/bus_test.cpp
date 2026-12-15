#include "bus.h"

#include <algorithm>
#include <atomic>
#include <map>
#include <memory>
#include <set>
#include <cassert>
#include <cstdio>
#include <string>
#include <thread>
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

class TestWakeSink final : public WakeSink {
public:
    WakeDeliveryOutcome::Kind next_kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    ReconcileProbe probe_result = ReconcileProbe::ConfirmedAccepted;
    std::string fail_detail = "mock driver launch failed";
    std::vector<WakeDeliveryRequest> delivered;

    WakeDeliveryOutcome deliver(const WakeDeliveryRequest& req) override {
        delivered.push_back(req);
        if (next_kind == WakeDeliveryOutcome::Kind::FailedStart) {
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::FailedStart, {}, fail_detail};
        }
        if (next_kind == WakeDeliveryOutcome::Kind::BusyRetryLater) {
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::BusyRetryLater, {}, "driver busy"};
        }
        if (next_kind == WakeDeliveryOutcome::Kind::DispatchedPendingConfirm) {
            return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::DispatchedPendingConfirm, {}, {}};
        }
        return WakeDeliveryOutcome{WakeDeliveryOutcome::Kind::AcceptedInTurn,
                                   "vt-" + std::to_string(req.expected_attempt), {}};
    }

    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return probe_result;
    }
};

void test_addressing_and_sessions() {
    std::printf("-- addressing_and_sessions\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);

    const std::string guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";
    check(!bus.init_home("not-a-guid").ok, "bad server guid refused");
    check(bus.init_home(guid, "000000000000000a").ok, "init_home succeeds");

    // #1016 §2.4 uniqueness-by-construction name validation
    check(!bus.add_ai("rowan.2").ok, "AI name ending in .<digits> refused");
    check(!bus.add_ai(guid).ok, "AI name shaped like GUID refused");
    // One name, one directory on every platform: names Windows would alter or alias are refused everywhere.
    for (const char* aliased : {"emma.", "emma..", "con", "CON", "Nul", "aux.txt", "prn.tar.gz", "com1", "COM9.x",
                                "lpt1", "lpt0", "com0", "emma~1"}) {
        check(!bus.add_ai(aliased).ok, (std::string("Windows-aliased AI name refused: ") + aliased).c_str());
    }
    for (const char* fine : {"console", "connie", "com", "com10", "lpt", "lptx", "nulla", "e.mma", "aux-2"}) {
        std::string why;
        check(valid_ai_name(fine, &why), (std::string("near-miss AI name accepted: ") + fine).c_str());
    }
    check(bus.add_ai("emma", "studio", {"emma-code"}).ok, "add emma + emma-code");
    check(bus.add_ai("rowan", "studio", {"rowan-code"}).ok, "add rowan + rowan-code");

    std::uint64_t e1 = 0, e2 = 0, r1 = 0;
    check(bus.open_session("emma", e1, "Core L3!!", "studio", true).ok, "open emma session 1");
    check(bus.open_session("emma", e2, "second", "studio", true).ok, "open emma session 2");
    check(bus.open_session("rowan", r1, "coord", "studio", false).ok, "open rowan session 1");

    // Precedence & normalization (#1016 §2.1-2.2)
    check(bus.set_session_slug(e1, "code").code == "address_taken", "slug 'code' refused against outside emma-code");
    check(bus.set_session_slug(e1, "test.99").code == "bad_slug", "slug ending in .<digits> refused");

    // Bare name reaches continuing session (e1); self-send refused, cross-session same-AI works
    SendReceipt self = bus.send(SendRequest{e1, {}, "emma", "hi", "body", {}, {}});
    check(!self.status.ok && self.status.code == "self_send", "direct self-send to same session refused");

    SendReceipt cross_same = bus.send(SendRequest{e1, {}, "emma." + std::to_string(e2), "self-other", "cross session", {}, {}});
    check(cross_same.status.ok && cross_same.target_session == e2, "cross-session same-AI delivery succeeds");

    // nexus/ stripping + case-insensitive lookup + short slug lookup
    SendReceipt prefixed = bus.send(SendRequest{r1, {}, "NEXUS/EMMA", "prefixed", "hello emma", {}, {}});
    check(prefixed.status.ok && prefixed.target_session == e1, "nexus/emma routes to continuing e1");

    SendReceipt by_slug = bus.send(SendRequest{r1, {}, "EMMA-CORE-L3", "by-slug", "hi slug", {}, {}});
    check(by_slug.status.ok && by_slug.target_session == e1, "case-insensitive slug routing works");

    // Permanent <server_guid>.<id> identity
    const std::string perm_e2 = guid + "." + std::to_string(e2);
    SendReceipt by_perm = bus.send(SendRequest{r1, {}, perm_e2, "by-guid", "hi permanent id", {}, {}});
    check(by_perm.status.ok && by_perm.target_session == e2, "permanent <guid>.<id> routing works");

    // Foreign nexus identity refused until v2-coordination
    SendReceipt foreign = bus.send(SendRequest{r1, {}, "11111111-2222-7333-8444-555555555555.42", "x", "hi", {}, {}});
    check(!foreign.status.ok && foreign.status.code == "cross_nexus_unsupported", "foreign GUID refused cleanly");

    // Outside-session endpoint (<ai>-code) must NOT carry nexus/
    SendReceipt bad_code = bus.send(SendRequest{e1, {}, "nexus/rowan-code", "x", "hi", {}, {}});
    check(!bad_code.status.ok && bad_code.status.code == "outside_not_local", "nexus/<ai>-code refused");

    std::string relayed_to;
    bus.set_outside_relay_fn([&](const std::string& ep, const SendRequest&) {
        relayed_to = ep;
        return Status::Ok();
    });
    SendReceipt ok_code = bus.send(SendRequest{e1, {}, "rowan-code", "outside", "outside ping", {}, {}});
    check(ok_code.status.ok && ok_code.outside_bridge && relayed_to == "rowan-code", "rowan-code routes to outside bridge");

    // Reply strictly validates original sender identity
    check(bus.dispatch_session(e2).status.ok, "dispatch e2 ok");
    SendReceipt bad_reply = bus.send(SendRequest{e2, {}, "emma", "re", "wrong recipient", by_perm.message_id, {}});
    check(!bad_reply.status.ok && bad_reply.status.code == "reply_target_mismatch", "reply target mismatch refused");
    SendReceipt good_reply = bus.send(SendRequest{e2, {}, "rowan", "re", "good reply", by_perm.message_id, {}});
    check(good_reply.status.ok, "reply to original sender succeeds");

    // Archive continuing session e1 -> continuing advances to e2; untaken mail moves; archived short addr refused
    check(bus.archive_session(e1).ok, "archive e1 succeeds");
    SendReceipt after_arch_short = bus.send(SendRequest{r1, {}, "emma-core-l3", "s", "should fail", {}, {}});
    check(!after_arch_short.status.ok && after_arch_short.status.code == "archived_short_address" &&
          after_arch_short.status.message.find(guid + ".1") != std::string::npos,
          "archived short address refused naming lastHolder and continuing session");

    SendReceipt after_arch_perm = bus.send(SendRequest{r1, {}, guid + ".1", "id-fwd", "should forward to e2", {}, {}});
    check(after_arch_perm.status.ok && after_arch_perm.target_session == e2, "archived permanent identity forwards to e2");
    check(bus.delivery_status("rowan", prefixed.message_id).find("waiting") != std::string::npos,
          "moved untaken message moved from e1 to e2");

    // Lowercase bridge receive + upstream_id dedup + 7d drain window
    SendReceipt upper_bridge = bus.receive_bridge(BridgeReceiveRequest{"nexus/Emma.2", "u-1", "rowan-code", "hi", "body", {}});
    check(!upper_bridge.status.ok && upper_bridge.status.code == "bad_bridge_stream", "uppercase bridge stream refused");
    SendReceipt br1 = bus.receive_bridge(BridgeReceiveRequest{"nexus/emma.2", "u-1", "rowan-code", "hi", "bridge body", {}});
    check(br1.status.ok, "lowercase bridge receive accepted");
    SendReceipt br1_dup = bus.receive_bridge(BridgeReceiveRequest{"nexus/emma.2", "u-1", "rowan-code", "hi", "bridge body", {}});
    check(br1_dup.status.ok && br1_dup.message_id.empty(), "duplicate upstream_id deduplicated cleanly");

    // Retired stream within 7d forwards via identity, after 7d returns "refused: retired address"
    SendReceipt br_ret = bus.receive_bridge(BridgeReceiveRequest{"nexus/emma-core-l3", "u-2", "rowan-code", "drain", "within 7d", {}});
    check(br_ret.status.ok && br_ret.target_session == e2, "7d bridge drain forwards to continuing e2");
    clock.advance(kBridgeDrainMs + 1000);
    bus.tick();
    SendReceipt br_exp = bus.receive_bridge(BridgeReceiveRequest{"nexus/emma-core-l3", "u-3", "rowan-code", "expired", "past 7d", {}});
    check(!br_exp.status.ok && br_exp.status.code == "retired_address", "expired bridge stream returns retired refusal");
    check(bus.who().find("server=" + guid) != std::string::npos, "who lists server GUID");
}

void test_secret_scanner_gate() {
    std::printf("-- secret_scanner_gate\n");
    MemoryStoreBackend store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    scanner.add_known_secret("custom_vault_secret", "topsecret-token-xyz-999");
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
    check(bus.add_ai("emma").ok, "add emma");
    check(bus.add_ai("rowan").ok, "add rowan");
    std::uint64_t e1 = 0, r1 = 0;
    check(bus.open_session("emma", e1).ok, "open e1");
    check(bus.open_session("rowan", r1).ok, "open r1");

    const std::string leaks[] = {
        "sk-ant-api03-abcdefghijklmnopqrstuvwxyz1234",
        "sk-proj-abcdefghijklmnopqrstuvwxyz1234",
        "AKIAIOSFODNN7EXAMPLE",
        "ghp_1234567890abcdef1234567890abcdef",
        "xoxb-1234567890-1234567890-abcdefghijkl",
        "AGE-SECRET-KEY-1QQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQQ",
        "-----BEGIN OPENSSH PRIVATE KEY-----\nabc\n-----END OPENSSH PRIVATE KEY-----",
        "topsecret-token-xyz-999"
    };
    for (const auto& secret : leaks) {
        const SendReceipt rc = bus.send(SendRequest{e1, {}, "rowan", "leak test", "here: " + secret, {}, {}});
        check(!rc.status.ok && rc.status.code == "secret_detected", "secret send refused");
        check(rc.status.message.find(secret) == std::string::npos, "refusal never echoes secret bytes");
    }
    check(bus.snapshot().messages.empty(), "refused secret messages never persisted in store");
    check(!bus.board_post(BoardPostRequest{"emma", {}, "token=ghp_1234567890abcdef1234567890abcdef", {}}).status.ok,
          "board_post refuses secret material");
    check(!bus.schedule(ScheduleRequest{e1, "emma", "rowan", "wake", "sk-ant-api03-secretvalue12345678", "", "10m", "", ""}).status.ok,
          "schedule refuses secret material");

    // Redact mode stores only redacted placeholder
    BusEngine redact_bus(store, clock, scanner, sink, BusOptions{SecretPolicy::Redact, true, false});
    const SendReceipt red = redact_bus.send(SendRequest{e1, {}, "rowan", "check key", "key AKIAIOSFODNN7EXAMPLE here", {}, {}});
    check(red.status.ok, "redact policy delivers sanitized message");
    check(sink.delivered.back().prompt.find("AKIAIOSFODNN7EXAMPLE") == std::string::npos &&
          sink.delivered.back().prompt.find("[REDACTED:aws_access_key]") != std::string::npos,
          "redacted message replaces secret before storage/delivery");
}

void test_duty_availability_and_friend_notes() {
    std::printf("-- duty_availability_and_friend_notes\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
    check(bus.add_ai("emma").ok, "add emma");
    check(bus.add_ai("rowan").ok, "add rowan");
    std::uint64_t e1 = 0, r1 = 0;
    check(bus.open_session("emma", e1, {}, "local", true).ok, "open e1");
    check(bus.open_session("rowan", r1, {}, "local", true).ok, "open r1");

    // Off-duty holds peer mail and informs sender, never dispatches while off
    check(bus.set_duty("rowan", Duty::Off, "+2h", "reading design doc", r1).ok, "rowan sets off duty");
    const SendReceipt held_rc = bus.send(SendRequest{e1, {}, "rowan", "review", "please check PR", {}, {}});
    check(held_rc.status.ok && held_rc.stage == MessageStage::Held &&
          held_rc.status_line.find("off duty") != std::string::npos,
          "peer mail held with off-duty presence reason");
    check(bus.dispatch_session(r1).attempted_messages == 0, "dispatch while off duty delivers 0 peer msgs");

    // Fresh session gets zero return summary; replied session receives full return summary
    std::string fresh_summary;
    check(bus.set_duty("rowan", Duty::On, {}, {}, r1, &fresh_summary).ok, "set duty On");
    check(fresh_summary.empty(), "fresh un-replied session suppressed return summary");
    check(bus.dispatch_session(r1).status.ok, "dispatch r1"); // delivers held_rc & marks r1 replied
    check(bus.delivery_status("emma", held_rc.message_id).rfind("DELIVERED", 0) == 0, "held message delivered after On duty");

    // Put rowan off duty again, seed Collaborator availability, send 2 msgs, resume -> ReturnSummary!
    bus.set_availability("emma", RuntimeAvailability{false, true, 1'796'003'600, 0, false, {}, false, 0, bit(NoteKind::Stopped)});
    FriendStatus ef;
    ef.name = "emma";
    ef.state = "idle";
    ef.out_of_credits = true;
    ef.least_left = 0;
    ef.reset_at = 1'796'003'600;
    ef.children = {"child-1"};
    FriendStatus rf;
    rf.name = "rowan";
    rf.state = "idle";
    rf.off_duty = true;
    bus.update_friends({ef, rf});

    check(bus.set_duty("rowan", Duty::Off, "+1h", "focus", r1).ok, "set duty Off");
    const SendReceipt m1 = bus.send(SendRequest{e1, {}, "rowan", "first", "msg 1", {}, {}});
    clock.advance(5000);
    const SendReceipt m2 = bus.send(SendRequest{e1, {}, "rowan", "second", "msg 2", {}, {}});
    check(m1.status.ok && m2.status.ok, "both queued while off duty");

    // Available prevents mid-turn delivery while turn_open = true!
    std::string resume_summary;
    check(bus.set_duty("rowan", Duty::Available, {}, {}, r1, &resume_summary).ok, "set duty Available");
    check(resume_summary.find("[nexus: since you were last here]") != std::string::npos &&
          resume_summary.find("Collaborator availability:") != std::string::npos &&
          resume_summary.find("Emma offline for credits; 1 child running") != std::string::npos &&
          resume_summary.find("follows emma's message") != std::string::npos,
          "return summary lists availability, waiting mail chain, and presence");

    bus.on_driver_state(r1, DriverSessionState{true, true, 0, clock.now_ms(), false, true}); // human turn open
    check(bus.dispatch_session(r1).attempted_messages == 0, "available duty never injects mid-turn");
    bus.on_driver_state(r1, DriverSessionState{true, false, 0, clock.now_ms(), false, false}); // turn closed
    check(bus.dispatch_session(r1).delivered_messages == 2, "available duty delivers batch when idle");

    // FriendNotes v1.0.35 parity: immediate 0ms bypass, 0% credit, reliesOn override, stuck & landed
    FriendNotes fn;
    FriendStatus a1;
    a1.name = "stella"; a1.state = "working"; a1.least_left = 50;
    FriendStatus a2;
    a2.name = "emma"; a2.state = "idle"; a2.least_left = 50;
    fn.observe(1000, {a1, a2}, {}, [](const std::string&) { return bit(NoteKind::Stopped); }, {},
               [](const std::string& to, const std::string& about) { return to == "emma" && about == "stella"; });
    // Even with NoteKind::Stopped muted, reliesOn override delivers Stella blocked/driver-down immediately (0ms)!
    a1.state = "down";
    a1.offline = "driver down: crash";
    a1.children = {"worker-1", "worker-2"};
    fn.observe(1001, {a1, a2}, {Undelivered{"nx-1", "emma", "stella"}},
               [](const std::string&) { return bit(NoteKind::Stopped); }, {},
               [](const std::string& to, const std::string& about) { return to == "emma" && about == "stella"; });
    const auto notes_now = fn.ready("emma", 1001); // 0 ms elapsed since observe!
    check(!notes_now.empty() && notes_now[0].find("2 children running") != std::string::npos,
          "FriendNotes immediate 0ms bypass + reliesOn mute override + child count verified");
    fn.given("emma", 1001);
}

void test_reconcile_and_wake_failures() {
    std::printf("-- reconcile_and_wake_failures\n");
    MemoryStoreBackend store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
    check(bus.add_ai("emma").ok, "add emma");
    check(bus.add_ai("rowan").ok, "add rowan");
    std::uint64_t e1 = 0, r1 = 0, r2 = 0, auth_s = 0, unauth_s = 0;
    check(bus.open_session("emma", e1).ok, "open e1");
    check(bus.open_session("rowan", r1, "one", "local", true).ok, "open r1");
    auth_s = r1;
    check(bus.open_session("rowan", r2, "two", "local", false).ok, "open r2");
    unauth_s = r2;

    // WakeFailed preserves message and retries cleanly
    const SendReceipt m1 = bus.send(SendRequest{e1, {}, "rowan." + std::to_string(r1), "retry", "will fail first", {}, {}});
    sink.next_kind = WakeDeliveryOutcome::Kind::FailedStart;
    const DispatchReport rep1 = bus.dispatch_session(auth_s);
    check(rep1.wake_failed_messages == 1 &&
          bus.delivery_status("emma", m1.message_id).rfind("WAKE FAILED", 0) == 0,
          "wake_failed preserved with detail");

    sink.next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
    check(bus.dispatch_session(auth_s).attempted_messages == 1, "wake_failed message retried into TakenPending");
    check(bus.delivery_status("emma", m1.message_id).find("awaiting confirmation") != std::string::npos,
          "TakenPending reports awaiting confirmation");

    // Capable archive + Reconcile Negative moves message to continuing session (r2)!
    sink.probe_result = WakeSink::ReconcileProbe::ConfirmedNotAccepted;
    check(bus.archive_session(auth_s).ok, "archive r1 runs reconcile first");
    const auto r2_msgs = bus.messages_for_session(unauth_s);
    check(r2_msgs.size() == 1 && r2_msgs[0].id == m1.message_id && r2_msgs[0].stage == MessageStage::Queued,
          "reconciled-negative after archive moved message to continuing r2");

    // Non-authoritative session exit transitions TakenPending -> Unknown and emits one-time warning!
    sink.next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
    check(bus.dispatch_session(unauth_s).status.ok, "dispatch unauth_s pending");
    check(bus.on_driver_exit(unauth_s).ok, "on_driver_exit unauth_s");
    check(bus.delivery_status("emma", m1.message_id).rfind("UNKNOWN:", 0) == 0,
          "non-authoritative driver exit marks TakenPending as Unknown (never retried)");

    // Next dispatch on unauth_s includes one-time Unknown explanation
    const SendReceipt m2 = bus.send(SendRequest{e1, {}, "rowan", "next", "after unknown", {}, {}});
    sink.next_kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    check(bus.dispatch_session(unauth_s).status.ok, "dispatch unauth_s after unknown");
    check(sink.delivered.back().prompt.find("unknown status and may have been accepted") != std::string::npos,
          "one-time unknown notice surfaced on next turn");
    (void)m2;
}

void test_scheduled_and_repeating() {
    std::printf("-- scheduled_and_repeating\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
    check(bus.add_ai("emma").ok, "add emma");
    check(bus.add_ai("rowan").ok, "add rowan");
    std::uint64_t e1 = 0, r1 = 0, r2 = 0;
    check(bus.open_session("emma", e1, {}, "local", true).ok, "open e1");
    check(bus.open_session("rowan", r1, "first", "local", true).ok, "open r1");
    check(bus.open_session("rowan", r2, "second", "local", true).ok, "open r2");

    // Parameter validation
    check(!bus.schedule(ScheduleRequest{e1, "emma", "emma", "s", "b", "", "1m", "2m", "k"}).status.ok,
          "every < 5m refused");
    check(!bus.schedule(ScheduleRequest{e1, "emma", "emma", "s", "b", "", "", "10m", ""}).status.ok,
          "every without key refused");
    check(!bus.schedule(ScheduleRequest{e1, "emma", "emma", "s", "b", "2020-01-01T00:00:00Z", "", "", ""}).status.ok,
          "past UTC time refused");

    // Key replacement rather than stacking
    const ScheduleReceipt k1 = bus.schedule(ScheduleRequest{e1, "emma", "emma", "v1", "one", "", "10m", "10m", "ci-watch"});
    const ScheduleReceipt k2 = bus.schedule(ScheduleRequest{e1, "emma", "emma", "v2", "two", "", "10m", "10m", "ci-watch"});
    check(k1.status.ok && k2.status.ok && k2.replaced_id == k1.id && bus.snapshot().wakes.size() == 1,
          "same (sender, key) replaces existing timer instead of stacking");

    // Collapse missed cadence ticks while busy/down into ONE single delivery!
    clock.advance(45ull * 60'000); // 45m forward (4.5 intervals of 10m!)
    check(bus.tick() == 1, "missed cadence ticks collapse into single delivery");
    check(bus.tick() == 0, "immediate second tick does not double fire");
    const auto wakes = bus.snapshot().wakes;
    check(wakes.size() == 1 && wakes[0].due_at_ms > clock.now_ms(), "next timer due strictly in future after collapse");

    // Bare target resolves at fire time vs fixed short address resolved at set time
    const ScheduleReceipt bare = bus.schedule(ScheduleRequest{e1, "emma", "rowan", "bare", "fire time", "", "5m", "", ""});
    check(bare.status.ok, "bare wake scheduled");
    check(bus.archive_session(r1).ok, "archive r1"); // rowan continuing switches to r2!
    clock.advance(5ull * 60'000);
    check(bus.tick() >= 1, "bare wake fired");
    bool hit_r2 = false;
    for (const auto& m : bus.messages_for_session(r2)) {
        if (m.subject == "bare") hit_r2 = true;
    }
    check(hit_r2, "bare target resolved at fire time to current continuing r2");

    // Self one-shot wake updates waitingUntil while repeating timer does not; cancel works
    const ScheduleReceipt self_wake = bus.schedule(ScheduleRequest{e1, "emma", "emma", "ping", "self wake", "", "20m", "", ""});
    check(self_wake.status.ok && bus.who().find("waiting until") != std::string::npos, "one-shot self wake lights waiting");
    check(bus.cancel_wake("rowan", self_wake.id).code == "forbidden", "third party cancel refused");
    check(bus.cancel_wake("emma", self_wake.id).ok, "author cancel succeeds");
}

void test_board_cas_and_concurrency() {
    std::printf("-- board_cas_and_concurrency\n");
    MemoryStoreBackend store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
    check(bus.add_ai("emma").ok, "add emma");
    check(bus.add_ai("rowan").ok, "add rowan");
    check(bus.add_ai("stella").ok, "add stella");

    // Shared, ForYou, Private visibility
    const BoardPostReceipt sh = bus.board_post(BoardPostRequest{"emma", {}, "shared task", {NoteAttachment{"patch.diff", "cid-1", 1024, "abcd"}}});
    const BoardPostReceipt fy = bus.board_post(BoardPostRequest{"emma", "rowan", "for rowan only", {}});
    const BoardPostReceipt pr = bus.board_post(BoardPostRequest{"emma", "emma", "emma private", {}});
    check(sh.status.ok && fy.status.ok && pr.status.ok, "shared, directed, private notes posted");

    // Attachments validation
    check(!bus.board_post(BoardPostRequest{"emma", {}, "bad path", {NoteAttachment{"../etc/passwd", "x", 10, "a"}}}).status.ok,
          "attachment traversal rejected");
    check(!bus.board_post(BoardPostRequest{"emma", {}, "too big", {NoteAttachment{"huge.bin", "x", kMaxFileBytes + 1, "a"}}}).status.ok,
          "attachment > 10 MiB rejected");

    // Visibility checks
    BoardNote tmp;
    std::string fmt;
    check(bus.board_read("stella", sh.id, tmp, fmt).ok, "stella reads shared note");
    check(!bus.board_read("stella", fy.id, tmp, fmt).ok, "stella cannot read emma->rowan note");
    check(!bus.board_read("rowan", pr.id, tmp, fmt).ok, "rowan cannot read emma private note");
    check(bus.board("stella").find("shared task") != std::string::npos &&
          bus.board("rowan").find("For you:") != std::string::npos &&
          bus.board("emma").find("Private:") != std::string::npos,
          "board sections filter accurately per viewer");

    // Concurrent multi-engine CAS take race across 8 threads -> EXACTLY ONE WINNER!
    std::atomic<int> wins{0};
    std::atomic<int> already_taken{0};
    std::vector<std::thread> threads;
    const char* takers[8] = {"emma", "rowan", "stella", "emma", "rowan", "stella", "emma", "rowan"};
    for (int i = 0; i < 8; ++i) {
        threads.emplace_back([&, i]() {
            TestWakeSink local_sink;
            BusEngine peer(store, clock, scanner, local_sink);
            const BoardTakeReceipt tr = peer.board_take(takers[i], sh.id);
            if (tr.status.ok) {
                wins.fetch_add(1, std::memory_order_relaxed);
            } else if (tr.status.code == "already_taken") {
                already_taken.fetch_add(1, std::memory_order_relaxed);
            }
        });
    }
    for (auto& t : threads) t.join();
    check(wins.load() == 1 && already_taken.load() == 7, "atomic CAS guarantees single board_take winner");
    check(bus.board("emma", false).find(sh.id) == std::string::npos, "taken note hidden from open board");
    check(bus.board("emma", true).find("[taken by ") != std::string::npos, "taken note visible in board all");
}


void test_store_refusals_cas_and_corruption() {
    std::printf("-- store_refusals_cas_and_corruption\n");
    MemoryStoreBackend store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    const std::string guid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";
    check(bus.init_home(guid).ok, "init_home ok");
    check(bus.add_ai("emma").ok, "add emma ok");
    check(bus.add_ai("rowan").ok, "add rowan ok");
    std::uint64_t e1 = 0, r1 = 0;
    check(bus.open_session("emma", e1).ok, "open e1");
    check(bus.open_session("rowan", r1).ok, "open r1");

    store.inject_conflict_once();
    const SendReceipt cas_ok = bus.send(SendRequest{e1, {}, "rowan", "cas", "retries cleanly", {}, {}});
    check(cas_ok.status.ok, "send recovers transparently across single CAS conflict");

    check(bus.set_read_only(true).ok, "set_read_only succeeds");
    check(bus.send(SendRequest{e1, {}, "rowan", "ro", "blocked", {}, {}}).status.code == "read_only",
          "read_only refuses send");
    check(bus.retire_home().ok, "retire_home marks retired & read-only");

    const std::string encoded = encode_state(bus.snapshot());
    check(!encoded.empty(), "encoded state non-empty");
    BusState decoded;
    check(decode_state(encoded, decoded).ok, "valid store decodes cleanly");
    check(decode_state("BADHDR\t2\n", decoded).code == "corrupt_store", "bad header refused");
    check(decode_state(encoded.substr(0, encoded.size() / 2), decoded).code == "corrupt_store",
          "truncated store refused");
    check(decode_state(encoded + "GARBAGE", decoded).code == "corrupt_store",
          "trailing bytes refused");
}


void test_a9_bus_hardening_scanner_cas_relay_confirm_corrupt_fifo_lease_and_sender() {
    std::printf("-- a9_bus_hardening\n");

    // 1. Scanner: NXKEY-SECRET-V2-, access_token, client_secret, oauth-token, refresh_token, and UNCLOSED PEM body!
    BuiltinSecretScanner scanner;
    for (const char* sample : {
             "key NXKEY-SECRET-V2-ABCDEFGHIJKLMNOPQRSTUVWXYZ1234567890+/==",
             "access_token=tok_live_1234567890abcdef",
             "client_secret: cs_prod_9876543210abcdef",
             "oauth-token=oa_secret_1122334455667788",
             "refresh_token: rf_secret_9988776655443322",
         }) {
        const ScanResult sr = scanner.scan(sample, SecretPolicy::Redact);
        check(!sr.clean, "new secret pattern flagged");
        check(sr.redacted_text.find("1234567890") == std::string::npos &&
              sr.redacted_text.find("9876543210") == std::string::npos &&
              sr.redacted_text.find("1122334455") == std::string::npos &&
              sr.redacted_text.find("9988776655") == std::string::npos,
              "new secret pattern redacted cleanly");
    }
    const std::string unclosed_pem = "header\n-----BEGIN PRIVATE KEY-----\nMIIEvgIBADANBgkqhkiG9w0BAQEFAASCBKgwggSk\nUNCLOSED_BODY_SECRET_LINE";
    const ScanResult pem_sr = scanner.scan(unclosed_pem, SecretPolicy::Redact);
    check(!pem_sr.clean && pem_sr.redacted_text.find("MIIEvgIBAD") == std::string::npos &&
          pem_sr.redacted_text.find("UNCLOSED_BODY_SECRET_LINE") == std::string::npos,
          "unclosed PEM private key body is completely redacted");

    // 2. CAS conflict on OutsideBridge send NEVER double-invokes outside_relay_fn_!
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    TestWakeSink sink;
    BusOptions opts;
    opts.pending_lease_ms = 5000;
    BusEngine bus(store, clock, scanner, sink, opts);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "init_home");
    check(bus.add_ai("emma", "studio", {"emma-code"}).ok, "add emma");
    check(bus.add_ai("rowan", "studio", {"rowan-code"}).ok, "add rowan");
    std::uint64_t e1 = 0, r1 = 0, r2 = 0;
    check(bus.open_session("emma", e1, "main", "studio", true).ok, "open e1");
    check(bus.open_session("rowan", r1, "s1", "studio", true).ok, "open r1");
    check(bus.open_session("rowan", r2, "s2", "studio", true).ok, "open r2");

    int relay_calls = 0;
    bus.set_outside_relay_fn([&](const std::string&, const SendRequest&) {
        ++relay_calls;
        return Status::Ok();
    });
    store.inject_conflict_once();
    const SendReceipt brc = bus.send(SendRequest{e1, {}, "rowan-code", "outside", "single send only", {}, {}});
    check(brc.status.ok && brc.outside_bridge && relay_calls == 1,
          "outside_relay_fn invoked strictly ONCE even across CAS retry");

    // 3. Validate from_ai against from_session on send() and schedule()!
    const SendReceipt spoof_from = bus.send(SendRequest{e1, "rowan", "rowan", "spoof", "mismatch", {}, {}});
    check(!spoof_from.status.ok && spoof_from.status.code == "sender_mismatch",
          "mismatched from_ai vs from_session refused");

    check(bus.schedule(ScheduleRequest{e1, "rowan", "emma", "s", "b", "", "10m", "", ""}).status.code == "sender_mismatch",
          "mismatched author_ai vs from_session refused in schedule");

    // 4. confirm_vendor_turn returns error when matching 0 TakenPending messages, and TakenPending lease expiry requeues!
    check(bus.confirm_vendor_turn(r1, 99999, "vt-none").code == "unknown_attempt",
          "confirm_vendor_turn with 0 matching messages returns unknown_attempt error");

    sink.next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
    check(bus.send(SendRequest{e1, "emma", "rowan.2", "lease-test", "pending msg", {}, {}}).status.ok, "send to r1");
    const DispatchReport dr1 = bus.dispatch_session(r1);
    check(dr1.status.ok && dr1.attempted_messages == 1 && sink.delivered.size() == 1, "dispatched into TakenPending");
    const std::uint64_t first_attempt = sink.delivered.back().expected_attempt;

    // Advance clock past pending_lease_ms (5000ms) -> dispatch_session requeues expired TakenPending and re-delivers!
    clock.advance(6000);
    sink.next_kind = WakeDeliveryOutcome::Kind::AcceptedInTurn;
    const DispatchReport dr2 = bus.dispatch_session(r1);
    check(dr2.status.ok && dr2.delivered_messages == 1, "expired TakenPending lease requeued and delivered");
    check(bus.confirm_vendor_turn(r1, first_attempt, "late-vt").code == "unknown_attempt",
          "stale confirm_vendor_turn after lease expiry refused");

    // 5. FIFO timestamp ordering preserved when releasing held / moved messages!
    sink.delivered.clear();
    check(bus.set_duty("rowan", Duty::Off).ok, "rowan off duty");
    check(bus.send(SendRequest{e1, {}, "rowan." + std::to_string(r2), "first-ts", "OLDER_MSG_100", {}, {}}).status.ok,
          "send older to r2");
    clock.advance(2000);
    check(bus.send(SendRequest{e1, {}, "rowan." + std::to_string(r1), "second-ts", "NEWER_MSG_200", {}, {}}).status.ok,
          "send newer to r1");
    // Archive r2 so OLDER_MSG_100 moves onto continuing session r1 AFTER NEWER_MSG_200 in vector position!
    check(bus.archive_session(r2).ok, "archive r2 moves older message onto r1");
    check(bus.set_duty("rowan", Duty::On).ok, "rowan back on duty");
    const DispatchReport dr_fifo = bus.dispatch_session(r1);
    check(dr_fifo.status.ok && dr_fifo.delivered_messages == 2 && !sink.delivered.empty(), "both messages delivered");
    const std::string& combined = sink.delivered.back().prompt;
    check(combined.find("OLDER_MSG_100") < combined.find("NEWER_MSG_200"),
          "FIFO timestamp ordering preserved across held release and session move");

    // 6. corrupt_store surfaced on decode failure across read/bridge/snapshot_checked!
    StoredState corrupt;
    corrupt.version = 0;
    corrupt.encoded_bytes = "CORRUPT_GARBAGE_BYTES";
    MemoryStoreBackend cstore;
    (void)cstore.commit(0, corrupt);
    BusEngine cbus(cstore, clock, scanner, sink);
    BusState out_st;
    check(cbus.snapshot_checked(out_st).code == "corrupt_store", "snapshot_checked surfaces corrupt_store");
    BoardNote bnote;
    std::string bfmt;
    check(cbus.board_read("emma", "n-1", bnote, bfmt).code == "corrupt_store", "board_read surfaces corrupt_store");
    check(cbus.receive_bridge(BridgeReceiveRequest{"nexus/emma.1", "rowan", "s", "b", {}, "up-1"}).status.code == "corrupt_store",
          "receive_bridge surfaces corrupt_store");
    check(cbus.who().find("corrupt_store") != std::string::npos, "who() surfaces corrupt_store");
}

} // namespace

// Closing a tab archives its session, and archiving is one way: no archive (of any session, in any
// order, through restarts and AI removal) ever sets another session's archived back to false, and
// the open set after a close is a subset of the open set before it. (v1 brought archived sessions
// back when an AI's tabs were closed; AppBus.tla ArchivedStaysArchived is this rule's model.)
void test_archive_is_one_way() {
    std::printf("-- archive_is_one_way\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    sink.next_kind = WakeDeliveryOutcome::Kind::DispatchedPendingConfirm;
    auto bus = std::make_unique<BusEngine>(store, clock, scanner, sink);
    check(bus->init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4", "0000000000000001").ok, "one-way: init");
    check(bus->add_ai("rowan").ok && bus->add_ai("emma").ok && bus->add_ai("johnny").ok, "one-way: add ais");

    std::vector<std::uint64_t> ids;
    const char* owners[] = {"rowan", "rowan", "emma", "rowan", "emma", "rowan", "johnny", "emma"};
    for (std::size_t i = 0; i < sizeof(owners) / sizeof(owners[0]); ++i) {
        std::uint64_t sid = 0;
        check(bus->open_session(owners[i], sid, i % 2 == 0 ? std::string{} : "tab" + std::to_string(i), "local", i == 0).ok,
              "one-way: open session");
        ids.push_back(sid);
    }
    // Mail in flight to every AI, so archive moves and holds messages as it goes.
    for (std::size_t i = 0; i < ids.size(); ++i) {
        clock.advance(1000);
        std::size_t j = (i + 1) % ids.size();
        while (std::string(owners[j]) == owners[i]) j = (j + 1) % ids.size();
        const SendReceipt rc = bus->send(SendRequest{ids[i], {}, owners[j], "s", "hi", {}, {}});
        check(rc.status.ok, "one-way: send");
    }
    (void)bus->dispatch_session(ids[1]);

    auto archived_of = [&](const BusState& st) {
        std::map<std::uint64_t, bool> out;
        for (const auto& s : st.sessions) out[s.id] = s.archived;
        return out;
    };
    auto open_of = [](const std::map<std::uint64_t, bool>& a) {
        std::set<std::uint64_t> out;
        for (const auto& [id, arch] : a) {
            if (!arch) out.insert(id);
        }
        return out;
    };
    auto close_and_check = [&](std::uint64_t target, const char* what) {
        const auto before = archived_of(bus->snapshot());
        clock.advance(1000);
        check(bus->archive_session(target).ok, what);
        const auto after = archived_of(bus->snapshot());
        bool none_unarchived = true;
        for (const auto& [id, arch] : before) {
            if (arch && !after.at(id)) none_unarchived = false;
            if (id != target && after.at(id) != arch) none_unarchived = false;
        }
        check(none_unarchived, "one-way: closing a session never un-archives or changes another session");
        check(after.at(target), "one-way: the closed session is archived");
        const auto ob = open_of(before);
        const auto oa = open_of(after);
        check(std::includes(ob.begin(), ob.end(), oa.begin(), oa.end()), "one-way: open set after a close is a subset of before");
        check(oa.count(target) == 0, "one-way: the closed session left the open set");
    };

    // Close in an order that hits the continuing session, a slugged tab, then a second close of the same
    // tab (a no-op that must stay archived), then every remaining tab of an AI, until none is open.
    const std::size_t order[] = {0, 3, 3, 2, 6, 1, 4, 5, 7, 0};
    for (std::size_t k = 0; k < sizeof(order) / sizeof(order[0]); ++k) {
        close_and_check(ids[order[k]], "one-way: archive");
        if (k == 4) {
            // A restart between closes must load every archived session still archived.
            const auto before = archived_of(bus->snapshot());
            bus = std::make_unique<BusEngine>(store, clock, scanner, sink);
            check(bus->simulate_restart_recovery().ok, "one-way: restart");
            check(archived_of(bus->snapshot()) == before, "one-way: restart keeps every archived flag");
        }
    }
    const auto end = archived_of(bus->snapshot());
    check(open_of(end).empty(), "one-way: every session closed stays closed");

    // Opening a new session never revives an archived one, and removing an AI leaves archived flags alone.
    std::uint64_t fresh = 0;
    check(bus->open_session("rowan", fresh).ok, "one-way: open a fresh rowan session");
    auto now = archived_of(bus->snapshot());
    for (const auto& [id, arch] : end) check(now.at(id) == arch, "one-way: opening a session leaves archived sessions archived");
    check(!now.at(fresh), "one-way: the fresh session is open");
    check(bus->remove_ai("emma").ok, "one-way: remove emma");
    now = archived_of(bus->snapshot());
    for (const auto& [id, arch] : end) check(!arch || now.at(id), "one-way: removing an AI un-archives nothing");
}


void test_dynamic_redactor_hook_refuses_send_wake_board() {
    std::printf("-- dynamic_redactor_hook_refuses_send_wake_board\n");
    const std::string secret = "fictional-bus-secret-99887766";
    auto fake_vault_scrub = [&](std::string_view in) -> std::string {
        std::string out(in);
        std::size_t pos = 0;
        while ((pos = out.find(secret, pos)) != std::string::npos) {
            out.replace(pos, secret.size(), "<FICTIONAL_SECRET>");
            pos += 18;
        }
        return out;
    };

    // Default SecretPolicy::Refuse: dynamic secret registered in vault redactor MUST be refused
    // across send (subject & body), schedule, and board_post before touching BusState.
    {
        MemoryStoreBackend store;
        ManualClock clock;
        BuiltinSecretScanner scanner;
        TestWakeSink sink;
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "dyn: init_home");
        check(bus.add_ai("emma").ok, "dyn: add emma");
        check(bus.add_ai("rowan").ok, "dyn: add rowan");
        std::uint64_t e1 = 0, r1 = 0;
        check(bus.open_session("emma", e1).ok, "dyn: open e1");
        check(bus.open_session("rowan", r1).ok, "dyn: open r1");

        bus.set_redactor(fake_vault_scrub);

        const SendReceipt rc_body = bus.send(SendRequest{e1, {}, "rowan", "hello", "val=" + secret, {}, {}});
        check(!rc_body.status.ok && rc_body.status.code == "secret_detected", "dyn: send body refused");
        check(rc_body.status.message.find(secret) == std::string::npos, "dyn: send refusal never echoes secret");

        const SendReceipt rc_subj = bus.send(SendRequest{e1, {}, "rowan", "subj " + secret, "clean body", {}, {}});
        check(!rc_subj.status.ok && rc_subj.status.code == "secret_detected", "dyn: send subject refused");
        check(rc_subj.status.message.find(secret) == std::string::npos, "dyn: subject refusal never echoes secret");

        const ScheduleReceipt rc_wake =
            bus.schedule(ScheduleRequest{e1, "emma", "rowan", "wake", "body " + secret, "", "10m", "", ""});
        check(!rc_wake.status.ok && rc_wake.status.code == "secret_detected", "dyn: schedule refused");

        const BoardPostReceipt rc_board =
            bus.board_post(BoardPostRequest{"emma", {}, "note with " + secret, {}});
        check(!rc_board.status.ok && rc_board.status.code == "secret_detected", "dyn: board_post refused");

        const BusState snap = bus.snapshot();
        check(snap.messages.empty(), "dyn: no refused messages stored");
        check(snap.wakes.empty(), "dyn: no refused wakes stored");
        check(snap.board.empty(), "dyn: no refused board notes stored");

        // Clean message still succeeds.
        const SendReceipt rc_ok = bus.send(SendRequest{e1, {}, "rowan", "clean", "ordinary text", {}, {}});
        check(rc_ok.status.ok, "dyn: clean send still succeeds");
    }

    // SecretPolicy::Redact mode: dynamic secret is scrubbed cleanly before persisting.
    {
        MemoryStoreBackend store;
        ManualClock clock;
        BuiltinSecretScanner scanner;
        TestWakeSink sink;
        BusOptions opts;
        opts.secret_policy = SecretPolicy::Redact;
        BusEngine bus(store, clock, scanner, sink, opts);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "dyn-redact: init_home");
        check(bus.add_ai("emma").ok, "dyn-redact: add emma");
        check(bus.add_ai("rowan").ok, "dyn-redact: add rowan");
        std::uint64_t e1 = 0, r1 = 0;
        check(bus.open_session("emma", e1).ok, "dyn-redact: open e1");
        check(bus.open_session("rowan", r1).ok, "dyn-redact: open r1");

        bus.set_redactor(fake_vault_scrub);

        check(bus.send(SendRequest{e1, {}, "rowan", "hello", "val=" + secret, {}, {}}).status.ok, "dyn-redact: send ok");
        check(bus.board_post(BoardPostRequest{"emma", {}, "note " + secret, {}}).status.ok, "dyn-redact: board ok");
        const BusState snap = bus.snapshot();
        check(snap.messages.size() == 1 && snap.messages[0].body.find(secret) == std::string::npos,
              "dyn-redact: stored message body scrubbed");
        check(snap.board.size() == 1 && snap.board[0].text.find(secret) == std::string::npos,
              "dyn-redact: stored board note scrubbed");
    }
}


void test_bus_read_delivery_and_attachment_redaction() {
    const std::string pre_secret = "mk_pre_hook_secret_334455";
    auto scrub_pre = [pre_secret](std::string_view in) -> std::string {
        std::string out(in);
        std::size_t pos = 0;
        while ((pos = out.find(pre_secret, pos)) != std::string::npos) {
            out.replace(pos, pre_secret.size(), "<PRE_SECRET>");
            pos += 12;
        }
        return out;
    };

    // 1. Store message, board note (with attachment name & content_id), and wake while redactor_ is NULL,
    //    then attach redactor_ and verify read + delivery paths scrub them!
    {
        MemoryStoreBackend store;
        ManualClock clock;
        BuiltinSecretScanner scanner;
        TestWakeSink sink;
        BusOptions opts;
        opts.auto_dispatch = false;
        BusEngine bus(store, clock, scanner, sink, opts);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "prehook: init_home");
        check(bus.add_ai("emma").ok, "prehook: add emma");
        check(bus.add_ai("rowan").ok, "prehook: add rowan");
        std::uint64_t e1 = 0, r1 = 0;
        check(bus.open_session("emma", e1).ok, "prehook: open e1");
        check(bus.open_session("rowan", r1).ok, "prehook: open r1");

        // Write while redactor_ is null.
        check(bus.send(SendRequest{e1, {}, "rowan", "subj " + pre_secret, "body " + pre_secret, {}, {}}).status.ok,
              "prehook: send stored before hook");
        const BoardPostReceipt bp = bus.board_post(BoardPostRequest{
            "emma", "rowan", "board " + pre_secret,
            {NoteAttachment{"file-" + pre_secret + ".txt", "cid-" + pre_secret, 12, "abcd"}}});
        check(bp.status.ok, "prehook: board_post stored before hook");
        check(bus.schedule(ScheduleRequest{e1, "emma", "rowan", "wake " + pre_secret, "wbody " + pre_secret,
                                           "", "1m", "", ""}).status.ok,
              "prehook: wake stored before hook");

        // Now install redactor_.
        bus.set_redactor(scrub_pre);

        // Read messages_for_session -> scrubbed
        const auto msgs = bus.messages_for_session(r1);
        check(msgs.size() == 1, "prehook: 1 message for r1");
        if (!msgs.empty()) {
            check(msgs[0].subject.find(pre_secret) == std::string::npos, "prehook: msg subject scrubbed on read");
            check(msgs[0].body.find(pre_secret) == std::string::npos, "prehook: msg body scrubbed on read");
            check(msgs[0].prompt.find(pre_secret) == std::string::npos, "prehook: msg prompt scrubbed on read");
        }

        // Read scheduled() listing -> scrubbed
        const std::string sched_txt = bus.scheduled("emma", e1);
        check(sched_txt.find(pre_secret) == std::string::npos, "prehook: scheduled() scrubbed on read");

        // Read board() listing -> scrubbed
        const std::string board_txt = bus.board("rowan", true);
        check(board_txt.find(pre_secret) == std::string::npos, "prehook: board() scrubbed on read");

        // Read board_read() -> note text, attachment name/content_id, formatted_out scrubbed
        BoardNote bn;
        std::string fmt;
        check(bus.board_read("rowan", bp.id, bn, fmt).ok, "prehook: board_read ok");
        check(bn.text.find(pre_secret) == std::string::npos, "prehook: board_read text scrubbed");
        check(!bn.files.empty() && bn.files[0].name.find(pre_secret) == std::string::npos,
              "prehook: board_read attachment name scrubbed");
        check(!bn.files.empty() && bn.files[0].content_id.find(pre_secret) == std::string::npos,
              "prehook: board_read attachment content_id scrubbed");
        check(fmt.find(pre_secret) == std::string::npos, "prehook: board_read formatted scrubbed");

        // board_take() -> returned note scrubbed
        const BoardTakeReceipt bt = bus.board_take("rowan", bp.id);
        check(bt.status.ok, "prehook: board_take ok");
        check(bt.note.text.find(pre_secret) == std::string::npos, "prehook: board_take text scrubbed");
        check(!bt.note.files.empty() && bt.note.files[0].name.find(pre_secret) == std::string::npos,
              "prehook: board_take attachment name scrubbed");

        // Advance clock & tick() -> due wake delivery & delivered prompt scrubbed
        clock.advance(65000);
        check(bus.tick() == 1, "prehook: tick fired 1 wake");
        (void)bus.dispatch_all();
        check(!sink.delivered.empty(), "prehook: sink received deliveries");
        for (const auto& d : sink.delivered) {
            check(d.prompt.find(pre_secret) == std::string::npos, "prehook: delivered wake prompt scrubbed");
        }
        const auto after_msgs = bus.messages_for_session(r1);
        for (const auto& m : after_msgs) {
            check(m.subject.find(pre_secret) == std::string::npos, "prehook: tick msg subject scrubbed");
            check(m.body.find(pre_secret) == std::string::npos, "prehook: tick msg body scrubbed");
            check(m.prompt.find(pre_secret) == std::string::npos, "prehook: tick msg prompt scrubbed");
        }
    }

    // 2. Write-time scan on board_post attachment name and content_id (Refuse policy).
    {
        MemoryStoreBackend store;
        ManualClock clock;
        BuiltinSecretScanner scanner;
        TestWakeSink sink;
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "att-scan: init_home");
        check(bus.add_ai("emma").ok, "att-scan: add emma");
        bus.set_redactor(scrub_pre);

        const BoardPostReceipt bad_name = bus.board_post(BoardPostRequest{
            "emma", {}, "clean text", {NoteAttachment{"leak-" + pre_secret + ".bin", "cid-ok", 4, "abcd"}}});
        check(!bad_name.status.ok && bad_name.status.code == "secret_detected",
              "att-scan: attachment name secret refused");

        const BoardPostReceipt bad_cid = bus.board_post(BoardPostRequest{
            "emma", {}, "clean text", {NoteAttachment{"clean.bin", "cid-" + pre_secret, 4, "abcd"}}});
        check(!bad_cid.status.ok && bad_cid.status.code == "secret_detected",
              "att-scan: attachment content_id secret refused");

        check(bus.snapshot().board.empty(), "att-scan: no refused board notes stored");
    }
}

void test_refused_stored_ai_names_are_reported() {
    std::printf("-- refused_stored_ai_names_are_reported\n");
    // A name stored before the AI name rule refused it survives a load (stored state is not re-validated); the startup
    // report names it and why, while add_ai still refuses it. A removed AI and a valid one are not reported.
    MemoryStoreBackend seed_store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    NullWakeSink sink;
    BusEngine seed(seed_store, clock, scanner, sink);
    check(seed.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "refused-stored: init_home");
    check(seed.add_ai("emma").ok, "refused-stored: add emma");
    BusState st = seed.snapshot();
    check(refused_stored_ai_names(st).empty(), "refused-stored: nothing to report for valid names");
    AiEndpoint con;
    con.ai_uid = st.next_ai_uid++;
    con.name = "con";
    st.ais.push_back(con);
    AiEndpoint gone;
    gone.ai_uid = st.next_ai_uid++;
    gone.name = "emma~1";
    gone.removed = true;
    st.ais.push_back(gone);

    MemoryStoreBackend store;
    store.seed_legacy_blob(encode_state(st));
    BusEngine bus(store, clock, scanner, sink);
    check(bus.migrate_legacy().ok, "refused-stored: load the stored state");
    const std::vector<std::string> lines = refused_stored_ai_names(bus.snapshot());
    check(lines.size() == 1, "refused-stored: exactly one line, for the one live refused name");
    check(!lines.empty() && lines[0].find("'con'") != std::string::npos, "refused-stored: the line names the AI");
    check(!lines.empty() && lines[0].find("Windows device name") != std::string::npos,
          "refused-stored: the line says why");
    check(!bus.add_ai("con").ok, "refused-stored: add_ai still refuses the stored name");
}

const BusMessage* find_message(const BusState& st, const std::string& id) {
    for (const auto& m : st.messages) {
        if (m.id == id) return &m;
    }
    return nullptr;
}

// v1.0.50 / v1.0.55 parity (v1 #1134, #1170; docs/peer-talk.md, Addressing a conversation tab).
void test_tab_addressing() {
    std::printf("-- tab_addressing\n");
    MemoryStoreBackend store;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    TestWakeSink sink;
    BusEngine bus(store, clock, scanner, sink);
    check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "tab: init_home");
    check(bus.add_ai("emma").ok, "tab: add emma");
    check(bus.add_ai("rowan").ok, "tab: add rowan");
    std::uint64_t e1 = 0, e2 = 0, e3 = 0, r1 = 0, r2 = 0;
    check(bus.open_session("emma", e1, {}, "local", true).ok, "tab: open e1");
    check(bus.open_session("emma", e2, "second", "local", true).ok, "tab: open e2");
    check(bus.open_session("emma", e3, {}, "local", true).ok, "tab: open e3");
    check(bus.open_session("rowan", r1, {}, "local", true).ok, "tab: open r1");
    check(bus.open_session("rowan", r2, {}, "local", true).ok, "tab: open r2");
    const std::string s_e1 = std::to_string(e1), s_e2 = std::to_string(e2), s_e3 = std::to_string(e3);
    const std::string s_r1 = std::to_string(r1), s_r2 = std::to_string(r2);

    // One tab: nexus-<ai>-<id> reaches that session (not the continuing e1) and carries a Reply address line.
    SendReceipt one = bus.send(SendRequest{r2, {}, "nexus-emma-" + s_e2, "tab", "to e2", {}, {}});
    check(one.status.ok && one.target_session == e2, "tab: nexus-emma-<id> reaches that tab");
    {
        const BusState st = bus.snapshot();
        const BusMessage* m = find_message(st, one.message_id);
        check(m && m->prompt.find("Reply address: nexus-rowan-" + s_r2) != std::string::npos,
              "tab: tab-addressed message carries Reply address nexus-<sender>-<id>");
    }
    SendReceipt upper = bus.send(SendRequest{r1, {}, "NEXUS-Emma-" + s_e2, "tab", "upper", {}, {}});
    check(upper.status.ok && upper.target_session == e2, "tab: tab address is case-insensitive");

    // An ordinary AI name still reaches the continuing conversation, envelope unchanged.
    SendReceipt plain = bus.send(SendRequest{r1, {}, "emma", "plain", "to emma", {}, {}});
    check(plain.status.ok && plain.target_session == e1, "tab: bare name reaches continuing session");
    {
        const BusState st = bus.snapshot();
        const BusMessage* m = find_message(st, plain.message_id);
        check(m && m->prompt.find("Reply address:") == std::string::npos, "tab: ordinary envelope has no Reply address");
    }

    // Stale and wrong-owner addresses are refused and never open a tab.
    const std::size_t sessions_before = bus.snapshot().sessions.size();
    SendReceipt stale = bus.send(SendRequest{r1, {}, "nexus-emma-999", "x", "stale", {}, {}});
    check(!stale.status.ok && stale.status.code == "no_open_tab" &&
          stale.status.message.rfind("No open tab matches that address.", 0) == 0,
          "tab: stale tab address refused with v1 reason");
    SendReceipt wrong = bus.send(SendRequest{r1, {}, "nexus-emma-" + s_r2, "x", "wrong owner", {}, {}});
    check(!wrong.status.ok && wrong.status.code == "no_open_tab", "tab: wrong-owner tab address refused");
    SendReceipt ghost = bus.send(SendRequest{r1, {}, "nexus-nobody-*", "x", "no such AI", {}, {}});
    check(!ghost.status.ok && ghost.status.code == "no_open_tab", "tab: unknown AI tab address refused");
    check(bus.snapshot().sessions.size() == sessions_before, "tab: refused tab address opened no session");
    SendReceipt pref = bus.send(SendRequest{r1, {}, "nexus/nexus-emma-" + s_e2, "x", "prefixed", {}, {}});
    check(!pref.status.ok && pref.status.code != "no_open_tab", "tab: nexus/ prefixed form is not a tab address");

    // All tabs: one message per open tab, each with its own id.
    SendReceipt all = bus.send(SendRequest{r1, {}, "nexus-emma-*", "all", "every tab", {}, {}});
    check(all.status.ok && all.message_ids.size() == 3, "tab: nexus-emma-* reaches all three open tabs");
    {
        const BusState st = bus.snapshot();
        std::set<std::uint64_t> got;
        for (const auto& id : all.message_ids) {
            if (const BusMessage* m = find_message(st, id)) got.insert(m->to_session);
        }
        check(got == std::set<std::uint64_t>{e1, e2, e3}, "tab: wildcard messages go to e1, e2 and e3");
    }

    // Never back to the sender: all of its own AI's tabs reaches the others; naming only itself is refused.
    SendReceipt own_all = bus.send(SendRequest{e1, {}, "nexus-emma-*", "own", "my other tabs", {}, {}});
    {
        const BusState st = bus.snapshot();
        bool to_self = false;
        for (const auto& id : own_all.message_ids) {
            if (const BusMessage* m = find_message(st, id); m && m->to_session == e1) to_self = true;
        }
        check(own_all.status.ok && own_all.message_ids.size() == 2 && !to_self,
              "tab: send to own AI's tabs skips the sending tab");
    }
    SendReceipt own_one = bus.send(SendRequest{e1, {}, "nexus-emma-" + s_e1, "own", "me", {}, {}});
    check(!own_one.status.ok && own_one.status.code == "self_send" &&
          own_one.status.message.rfind("That address is this session; nothing is sent to yourself.", 0) == 0,
          "tab: address naming only the sender refused with v1 reason");

    // Replies: a reply naming the message ID goes back to the sending tab (r2, not continuing r1).
    SendReceipt back = bus.send(SendRequest{e2, {}, "rowan", "re", "back to r2", one.message_id, {}});
    check(back.status.ok && back.target_session == r2, "tab: reply by AI name returns to the sending tab");
    SendReceipt back_tab = bus.send(SendRequest{e2, {}, "nexus-rowan-" + s_r2, "re", "by tab", one.message_id, {}});
    check(back_tab.status.ok && back_tab.target_session == r2, "tab: reply to the sending tab's address works");
    SendReceipt other_tab = bus.send(SendRequest{e2, {}, "nexus-rowan-" + s_r1, "re", "wrong tab", one.message_id, {}});
    check(!other_tab.status.ok && other_tab.status.code == "reply_tab_mismatch" &&
          other_tab.status.message == "The tab address and the original sender of this reply differ.",
          "tab: reply whose tab address differs from the original sender refused");
    SendReceipt all_tabs_reply = bus.send(SendRequest{e2, {}, "nexus-rowan-*", "re", "all", one.message_id, {}});
    check(!all_tabs_reply.status.ok && all_tabs_reply.status.code == "reply_tab_mismatch",
          "tab: reply to all of the sender's tabs refused");
    SendReceipt wrong_ai = bus.send(SendRequest{e2, {}, "emma", "re", "wrong ai", one.message_id, {}});
    check(!wrong_ai.status.ok && wrong_ai.status.code == "reply_target_mismatch" &&
          wrong_ai.status.message == "Address the reply to the AI that sent the message.",
          "tab: reply to another AI refused with v1 reason");

    // A closed (archived) tab's address is stale.
    check(bus.archive_session(e3).ok, "tab: archive e3");
    SendReceipt closed = bus.send(SendRequest{r1, {}, "nexus-emma-" + s_e3, "x", "closed", {}, {}});
    check(!closed.status.ok && closed.status.code == "no_open_tab", "tab: archived tab's address refused");

    // Other callers of resolve_target: one tab resolves, the all-tabs form is an immediate send's alone.
    {
        const BusState st = bus.snapshot();
        const ResolvedTarget t1 = resolve_target(st, "nexus-emma-" + s_e2);
        check(t1.error.ok && t1.kind == ResolvedTarget::Kind::Session && t1.session_id == e2,
              "tab: resolve_target takes nexus-<ai>-<id>");
        const ResolvedTarget tw = resolve_target(st, "nexus-emma-*");
        check(!tw.error.ok && tw.error.code == "tab_wildcard_send_only", "tab: resolve_target refuses nexus-<ai>-*");
        check(tab_address("rowan", 7) == "nexus-rowan-7", "tab: tab_address form");
    }

    // A configured AI of that exact name wins over the tab form.
    check(bus.add_ai("nexus-emma-" + s_e2).ok, "tab: add AI named like a tab address");
    SendReceipt named = bus.send(SendRequest{r1, {}, "nexus-emma-" + s_e2, "x", "to the AI", {}, {}});
    check(named.status.ok && named.target_session != e2, "tab: an AI named like a tab address wins");
}

int main() {
    test_tab_addressing();
    test_addressing_and_sessions();
    test_secret_scanner_gate();
    test_dynamic_redactor_hook_refuses_send_wake_board();
    test_bus_read_delivery_and_attachment_redaction();
    test_duty_availability_and_friend_notes();
    test_reconcile_and_wake_failures();
    test_scheduled_and_repeating();
    test_board_cas_and_concurrency();
    test_store_refusals_cas_and_corruption();
    test_a9_bus_hardening_scanner_cas_relay_confirm_corrupt_fifo_lease_and_sender();
    test_archive_is_one_way();
    test_refused_stored_ai_names_are_reported();
    {
        // Per-record O(1) commit + one-time legacy single-blob migration.
        MemoryStoreBackend store;
        ManualClock clock(1'796'000'000'000ull);
        BuiltinSecretScanner scanner;
        NullWakeSink sink;
        BusEngine bus(store, clock, scanner, sink);
        check(bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok, "per-record: init_home");
        check(bus.add_ai("emma").ok, "per-record: add emma");
        check(bus.add_ai("rowan").ok, "per-record: add rowan");
        std::uint64_t se = 0, sr = 0;
        check(bus.open_session("emma", se, {}, "local", true).ok, "per-record: open emma");
        check(bus.open_session("rowan", sr, {}, "local", true).ok, "per-record: open rowan");
        for (int i = 0; i < 200; ++i) {
            SendRequest req;
            req.from_ai = "emma";
            req.from_session = se;
            req.to = "rowan";
            req.subject = "s-" + std::to_string(i);
            req.body = "b-" + std::to_string(i);
            check(bus.send(req).status.ok, "per-record: seed send");
        }
        SendRequest one;
        one.from_ai = "emma";
        one.from_session = se;
        one.to = "rowan";
        one.subject = "extra";
        one.body = "extra body";
        check(bus.send(one).status.ok, "per-record: 201st send");
        check(store.last_commit_puts() == 1, "per-record: 201st send puts only 1 record");
        check(store.last_commit_dels() == 0, "per-record: 201st send deletes 0 records");

        // Legacy single-blob migration
        const BusState before_mig = bus.snapshot();
        MemoryStoreBackend mig_store;
        mig_store.seed_legacy_blob(encode_state(before_mig));
        check(mig_store.has_legacy_blob(), "per-record: legacy blob seeded");
        BusEngine mig_bus(mig_store, clock, scanner, sink);
        check(mig_bus.migrate_legacy().ok, "per-record: migrate_legacy ok");
        check(!mig_store.has_legacy_blob(), "per-record: legacy blob deleted");
        check(mig_bus.snapshot().messages.size() == 201, "per-record: all 201 messages preserved");
    }
    std::printf("app_bus_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
