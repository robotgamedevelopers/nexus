// The bridge's inbound side, the half that runs nothing (app/bus/hook_frame.h, bus_hooks.h, models/BusHooks.tla):
// the hook's command line, the delivery decoder and the per-inbox supervisor, against v1's BusListeners and BusFrame
// (src/server/bus_listener.cpp, bus_frame.cpp at v1.0.80). Unit: no programs, no sockets, no files, time an argument.
#include "bridge.h"
#include "bus.h"
#include "bus_hooks.h"
#include "hook_frame.h"

#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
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

const char* const kGuid = "0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4";
const std::map<std::string, std::string> kEmma{{"emma", "127.0.0.1:6379"}};

bool has_notice(const HookEvents& ev, HookNoticeKind kind) {
    return std::any_of(ev.notices.begin(), ev.notices.end(), [&](const HookNotice& n) { return n.kind == kind; });
}

InboundResult result_of(InboundResult::Kind kind) {
    InboundResult r;
    r.kind = kind;
    return r;
}

// An apply that answers kind and counts its calls.
struct FakeApply {
    InboundResult::Kind kind = InboundResult::Kind::Applied;
    int calls = 0;
    InboundMail last;
    BusHooks::Apply fn() {
        return [this](const InboundMail& m) {
            ++calls;
            last = m;
            return result_of(kind);
        };
    }
};

const HookDelivery kMail{"1796003830024-0", "rowan-code", {}, "hello", "body"};

// Starts emma's hook at now; its generation.
std::uint64_t started(BusHooks& hooks, std::uint64_t now) {
    const HookEvents ev = hooks.tick(now);
    check(ev.actions.size() == 1 && ev.actions[0].kind == HookAction::Kind::Start && ev.actions[0].inbox == "emma",
          "one Start for emma");
    return ev.actions.empty() ? 0 : ev.actions[0].generation;
}

void test_command() {
    std::printf("-- command\n");
    const std::vector<std::string> words{"/opt/nexus/bin/nexus-bus-deliver", "/tmp/nexus-bus-abc/receive"};
    HookCommand bare;
    check(hook_command("emma", "127.0.0.1:6379", false, words, bare).ok, "built");
    check(bare.helper == "nova-bus", "the pinned helper is nova-bus");
    check(bare.args == std::vector<std::string>{"hook", "--as", "emma", "--exec",
                                                 "exec '/opt/nexus/bin/nexus-bus-deliver' '/tmp/nexus-bus-abc/receive'"},
          "bare names: hook --as <name> --exec <line>, as v1 Hook::start");
    check(bare.env == std::vector<std::string>{"NOVA_BUS_REDIS=127.0.0.1:6379", "NOVA_BUS_USER=bus"},
          "the Redis address and user in its environment, as v1");
    HookCommand prefixed;
    check(hook_command("emma", "127.0.0.1:6379", true, words, prefixed).ok, "built prefixed");
    check(prefixed.args == std::vector<std::string>{"hook", "--as", "nexus/emma", "--nexus-server", "--exec",
                                                     bare.args.back()},
          "prefixed names: --as nexus/<name> --nexus-server, as v1 outsideBusAs");
    check(hook_exec_line({"/a b/it's"}) == "exec '/a b/it'\\''s'", "a quote is closed, escaped and reopened, as v1");
    HookCommand out;
    for (const char* inbox : {"", "-emma", "nexus/emma", "two words"}) {
        check(!hook_command(inbox, "127.0.0.1:6379", false, words, out).ok, "a bad inbox is refused");
    }
    check(hook_command("emma", "10.0.0.1:6379", false, words, out).code == "bad_address", "not loopback: refused");
    check(hook_command("emma", "127.0.0.1:6379", false, {}, out).code == "bad_exec", "no helper: refused");
    check(kHookPasswordSecret == "NOVA_BUS_PASSWORD", "the password goes as NOVA_BUS_PASSWORD, as v1");
}

void test_loopback() {
    std::printf("-- loopback\n");
    check(hook_loopback_address("127.0.0.1:1") && hook_loopback_address("127.0.0.1:65535"), "ports 1..65535");
    for (const char* a : {"127.0.0.1:0", "127.0.0.1:65536", "127.0.0.1:", "127.0.0.1:63x", "localhost:6379",
                          "127.0.0.10:6379", "127.0.0.1:+6379", "127.0.0.1:-1"}) {
        check(!hook_loopback_address(a), "anything else is refused, as v1 loopback");
    }
}

void test_frame() {
    std::printf("-- frame\n");
    const std::string line = "1796003830024-0\tnexus/rowan\t1796003830000-3\tsub\\tject\tline\\none\\\\two\\r\n";
    HookDelivery d;
    check(decode_hook_delivery(line, d), "a delivery decodes");
    check(d.id == "1796003830024-0" && d.from == "nexus/rowan" && d.reply_to == "1796003830000-3" &&
              d.subject == "sub\tject" && d.body == "line\none\\two\r",
          "its fields, unescaped; a sender with '/' is read (the bridge refuses it)");
    // Every split, an escape's included: the decoder takes a chunk at a time.
    for (std::size_t cut = 0; cut <= line.size(); ++cut) {
        HookFrame f;
        const bool ok = f.feed(line.substr(0, cut)) == HookFrame::Fed::Ok &&
                        f.feed(line.substr(cut)) == HookFrame::Fed::Ok && f.ended() && f.delivery() == d;
        if (!ok) {
            check(false, "a split delivery decodes the same");
            break;
        }
    }
    check(decode_hook_delivery("1-0\tx-code\t-\ts\tb\n", d) && d.reply_to.empty(), "\"-\" is no reply id");
    const std::string id64 = std::string(62, '1') + "-0";
    check(decode_hook_delivery(id64 + "\tx\t-\ts\tb\n", d), "a 64-byte id is taken");
    check(!decode_hook_delivery("1" + id64 + "\tx\t-\ts\tb\n", d), "a 65-byte id is refused (v1's bound)");
    const std::string subject(kHookLineBytes, 's');
    check(decode_hook_delivery("1-0\tx\t-\t" + subject + "\tb\n", d), "a 1 MiB subject is taken");
    check(!decode_hook_delivery("1-0\tx\t-\t" + subject + "s\tb\n", d), "one byte more is refused");
    check(!decode_hook_delivery("1-0\tx\t-\t" + subject + "\\n\tb\n", d), "an escape past the bound is refused");
    const std::string body(5u << 20, 'b');
    check(decode_hook_delivery("1-0\tx\t-\ts\t" + body + "\n", d) && d.body.size() == body.size(),
          "no body is refused for its size (v1, owner 2026-11-30)");
    for (const char* bad : {"1-0\tx\\-y\t-\ts\tb\n", "1-0\tx\t-\ts\tb\tc\n", "1-0\tx\t-\ts\tb\r\n",
                            "1-0\tx\t-\ts\tb\\q\n", "10\tx\t-\ts\tb\n", "-0\tx\t-\ts\tb\n", "1-0\tx y\t-\ts\tb\n",
                            "1-0\tx\t7\ts\tb\n", "1-0\t\t-\ts\tb\n", "1-0\tx\t-\ts\n", "1-0\tx\t-\ts\tb\nmore",
                            "1-0\tx\t-\ts\tb"}) {
        HookDelivery out;
        check(!decode_hook_delivery(bad, out), "not a delivery: refused");
    }
    HookFrame f;
    check(f.feed("1-0\tx\t-\ts\tb\n") == HookFrame::Fed::Ok && f.feed("x") == HookFrame::Fed::Invalid,
          "bytes after the end are refused");
    check(f.feed("") == HookFrame::Fed::Invalid, "and it stays refused until reset");
    f.reset();
    check(f.feed("1-0\tx\t-\ts\tb\n") == HookFrame::Fed::Ok && f.ended(), "reset starts again");
}

void test_mapping() {
    std::printf("-- mapping\n");
    const InboundMail m = hook_inbound_mail("Emma", HookDelivery{"5-0", "rowan-code", "4-0", "s", "b"});
    check(m.inbox == "nexus/emma" && m.outside_id == "5-0" && m.from == "rowan-code" && m.reply_to == "4-0" &&
              m.subject == "s" && m.body == "b",
          "a delivery is the bridge's InboundMail on nexus/<inbox>, lowercase");
    check(hook_answer(result_of(InboundResult::Kind::Applied)) == HookAnswer::Acknowledge, "applied: acknowledged");
    check(hook_answer(result_of(InboundResult::Kind::Duplicate)) == HookAnswer::Acknowledge, "duplicate: acknowledged");
    check(hook_answer(result_of(InboundResult::Kind::Refused)) == HookAnswer::Acknowledge,
          "refused for good: acknowledged, never left to block the inbox");
    check(hook_answer(result_of(InboundResult::Kind::Retry)) == HookAnswer::Withhold, "not committed: withheld");
}

void test_refused_wait() {
    std::printf("-- refused_wait\n");
    const HookTiming t;
    const std::uint64_t want[] = {1000, 1000, 2000, 4000, 8000, 16000, 30000, 30000};
    for (std::uint64_t n = 1; n < 8; ++n) {
        check(hook_refused_wait(n, t) == want[n], "1 s doubling to 30 s, as v1 refusedRetryAfter");
    }
}

void test_start_claim_deliver() {
    std::printf("-- start_claim_deliver\n");
    BusHooks hooks;
    check(hooks.configure(kEmma, 100).actions.empty(), "configure starts nothing itself");
    std::uint64_t at = 0;
    check(hooks.next_due(at) && at == 100, "due at once");
    const std::uint64_t g = started(hooks, 100);
    check(hooks.tick(100).actions.empty(), "one hook per inbox: no second Start");
    check(hooks.view("emma")->phase == HookPhase::Running, "running");
    const HookEvents claim = hooks.status_line("emma", g, "HOOK OK name=emma", 100);
    check(claim.rehooks == std::vector<std::string>{"emma"}, "the claim runs the rehook on a hook that stays");
    FakeApply apply;
    const HookDeliverResult r = hooks.deliver("emma", g, kMail, apply.fn(), 101);
    check(r.applied && apply.calls == 1 && r.answer == HookAnswer::Acknowledge, "applied, then acknowledged");
    check(apply.last.inbox == "nexus/emma" && apply.last.outside_id == kMail.id, "through the bridge's receive");
    check(!hooks.deliver("emma", g + 7, kMail, apply.fn(), 101).applied && apply.calls == 1,
          "a delivery of another generation is withheld, unapplied");
    check(!hooks.deliver("rowan", g, kMail, apply.fn(), 101).applied, "an inbox not hooked: withheld");
}

void test_refusal_backoff_and_claim_gate() {
    std::printf("-- refusal_backoff_and_claim_gate\n");
    BusHooks hooks;
    (void)hooks.configure(kEmma, 0);
    std::uint64_t g = started(hooks, 0);
    FakeApply apply;
    apply.kind = InboundResult::Kind::Retry;
    const HookDeliverResult r = hooks.deliver("emma", g, kMail, apply.fn(), 10);
    check(r.answer == HookAnswer::Withhold && hooks.view("emma")->refused, "not committed: withheld, the end expected");
    check(!hooks.deliver("emma", g, kMail, apply.fn(), 10).applied, "nothing more from a hook told to withhold");
    check(hooks.exited("emma", g, true, 20).notices.empty(), "its end is by design: nothing said");
    HookView v = *hooks.view("emma");
    check(v.phase == HookPhase::Waiting && v.refusals == 1 && v.retry_at_ms == 1020, "waits 1 s");
    check(hooks.tick(1019).actions.empty(), "not before");
    g = started(hooks, 1020);
    // The claim of a hook that will end at its next delivery is held, said once.
    const HookEvents held = hooks.status_line("emma", g, "HOOK OK name=emma", 1020);
    check(held.rehooks.empty() && has_notice(held, HookNoticeKind::ClaimHeld) && hooks.view("emma")->held,
          "the claim is held while the inbox refuses (v1 BusClaimGate)");
    (void)hooks.deliver("emma", g, kMail, apply.fn(), 1030);
    (void)hooks.exited("emma", g, true, 1040);
    check(hooks.view("emma")->retry_at_ms == 3040, "the second refusal waits 2 s");
    g = started(hooks, 3040);
    const HookEvents again = hooks.status_line("emma", g, "HOOK OK name=emma", 3040);
    check(again.rehooks.empty() && again.notices.empty(), "held, and not said again");
    apply.kind = InboundResult::Kind::Applied;
    const HookDeliverResult taken = hooks.deliver("emma", g, kMail, apply.fn(), 3050);
    check(taken.answer == HookAnswer::Acknowledge && taken.events.rehooks == std::vector<std::string>{"emma"},
          "the held claim runs when a delivery is taken");
    v = *hooks.view("emma");
    check(v.refusals == 0 && !v.held, "a taken delivery resets the backoff");
    (void)hooks.exited("emma", g, true, 4000);
    check(hooks.view("emma")->retry_at_ms == 6000, "an end that is no refusal: 2 s");
}

void test_failures_said_once() {
    std::printf("-- failures_said_once\n");
    BusHooks hooks;
    (void)hooks.configure(kEmma, 0);
    std::uint64_t g = started(hooks, 0);
    check(has_notice(hooks.status_line("emma", g, "HOOK WAIT name=emma", 0), HookNoticeKind::InboxHeld),
          "another hook holds it: said");
    check(hooks.status_line("emma", g, "HOOK WAIT name=emma", 0).notices.empty(), "once");
    check(has_notice(hooks.exited("emma", g, false, 5, "no such helper"), HookNoticeKind::StartFailed),
          "could not start: said");
    g = started(hooks, 2005);
    check(hooks.exited("emma", g, false, 2006, "no such helper").notices.empty(), "the same failure is said once");
    g = started(hooks, 4006);
    check(has_notice(hooks.status_line("emma", g, "nova-bus hook: redis: connection refused", 4006),
                     HookNoticeKind::BusUnavailable),
          "Redis unreachable: said");
    (void)hooks.status_line("emma", g, "HOOK RECONNECTED name=emma", 4007);
    check(has_notice(hooks.status_line("emma", g, "nova-bus hook: cannot reach redis", 4008),
                     HookNoticeKind::BusUnavailable),
          "said again after a reconnect");
}

void test_parked() {
    std::printf("-- parked\n");
    BusHooks hooks;
    (void)hooks.configure(kEmma, 0);
    std::uint64_t g = started(hooks, 0);
    (void)hooks.status_line("emma", g, "nova-bus hook: unknown flag --nexus-server", 0);
    check(has_notice(hooks.exited("emma", g, true, 1), HookNoticeKind::ParkedTooOld), "too old: parked, said");
    check(hooks.tick(100000).actions.empty(), "never a silent retry");
    std::uint64_t at = 0;
    check(!hooks.next_due(at), "a parked hook waits on nothing in time");
    check(has_notice(hooks.unpark("emma", 200000), HookNoticeKind::Unparked), "what it waits for changed");
    g = started(hooks, 200000);
    check(!hooks.view("emma")->too_old, "a new hook starts clean");
    (void)hooks.status_line("emma", g, "nova-bus hook: --nexus-server refused: no mark", 200001);
    check(has_notice(hooks.exited("emma", g, true, 200002), HookNoticeKind::ParkedMarkRefused),
          "the mark refused: parked");
}

void test_mark_missing() {
    std::printf("-- mark_missing\n");
    BusHooks hooks;
    (void)hooks.configure(kEmma, 0);
    hooks.set_mark_problem("the mark is missing");
    const HookEvents first = hooks.tick(0);
    check(first.actions.empty() && has_notice(first, HookNoticeKind::MarkMissing), "no hook without the mark: said");
    check(hooks.view("emma")->retry_at_ms == 2000, "tried again after 2 s");
    check(hooks.tick(2000).notices.empty(), "said once");
    hooks.set_mark_problem({});
    const HookEvents back = hooks.tick(4000);
    check(back.actions.size() == 1 && has_notice(back, HookNoticeKind::MarkInPlace), "in place: hooked, said");
}

void test_release() {
    std::printf("-- release\n");
    BusHooks hooks;
    (void)hooks.configure({{"emma", "127.0.0.1:6379"}, {"rowan", "127.0.0.1:6379"}}, 0);
    const HookEvents start = hooks.tick(0);
    check(start.actions.size() == 2, "both start");
    const std::uint64_t ge = hooks.view("emma")->generation;
    const std::uint64_t gr = hooks.view("rowan")->generation;
    check(ge != gr, "each start its own generation");
    const HookEvents rel = hooks.release(10);
    check(rel.actions.size() == 2 && rel.actions[0].kind == HookAction::Kind::Release, "each asked to release");
    check(!hooks.released(), "not released while they run");
    FakeApply apply;
    check(!hooks.deliver("emma", ge, kMail, apply.fn(), 11).applied && apply.calls == 0,
          "a hook asked to release delivers nothing");
    check(hooks.status_line("emma", ge, "HOOK OK name=emma", 11).rehooks.empty(), "nor claims");
    (void)hooks.exited("emma", ge, true, 12);
    check(!hooks.view("emma"), "emma's ended: gone");
    check(hooks.tick(5009).actions.empty(), "rowan waited for up to 5 s");
    const HookEvents kill = hooks.tick(5010);
    check(kill.actions.size() == 1 && kill.actions[0].kind == HookAction::Kind::Kill && kill.actions[0].generation == gr,
          "past the release wait: killed");
    check(has_notice(kill, HookNoticeKind::KilledPastRelease), "said");
    check(!hooks.released(), "not released until it has ended");
    (void)hooks.exited("rowan", gr, true, 5011);
    check(hooks.released(), "released once every hook ended");
}

void test_readdress_waits_for_old_hook() {
    std::printf("-- readdress_waits_for_old_hook\n");
    BusHooks hooks;
    (void)hooks.configure(kEmma, 0);
    const std::uint64_t g = started(hooks, 0);
    const HookEvents ev = hooks.configure({{"emma", "127.0.0.1:7000"}}, 5);
    check(ev.actions.size() == 1 && ev.actions[0].kind == HookAction::Kind::Release, "the old hook asked to release");
    check(hooks.tick(5).actions.empty(), "no new hook while the old one runs");
    (void)hooks.exited("emma", g, true, 6);
    const HookEvents next = hooks.tick(6);
    check(next.actions.size() == 1 && next.actions[0].address == "127.0.0.1:7000" && next.actions[0].generation != g,
          "then the new one, on the new address");
    check(has_notice(hooks.configure({{"emma", "127.0.0.1:7000"}, {"bad name", "127.0.0.1:1"}}, 7),
                     HookNoticeKind::InvalidGrant),
          "a bad grant is refused, said");
    (void)hooks.configure({}, 8);
    check(hooks.view("emma")->phase == HookPhase::Releasing && !hooks.view("emma")->wanted, "dropped: released");
}

void test_stale_generation_ignored() {
    std::printf("-- stale_generation_ignored\n");
    BusHooks hooks;
    (void)hooks.configure(kEmma, 0);
    const std::uint64_t g1 = started(hooks, 0);
    (void)hooks.exited("emma", g1, true, 1);
    const std::uint64_t g2 = started(hooks, 2001);
    (void)hooks.exited("emma", g1, true, 2002);
    check(hooks.view("emma")->phase == HookPhase::Running && hooks.view("emma")->generation == g2,
          "an older hook's end changes nothing");
}

// The whole inbound path on the real bridge and bus: a crash between the commit and its acknowledgement redelivers,
// and the redelivery is a duplicate, acknowledged, applied once.
void test_real_bridge() {
    std::printf("-- real_bridge\n");
    MemoryStoreBackend bus_store;
    MemoryStoreBackend bridge_store;
    ManualClock clock;
    BuiltinSecretScanner scanner;
    NullWakeSink sink;
    auto bus = std::make_unique<BusEngine>(bus_store, clock, scanner, sink);
    check(bus->init_home(kGuid).ok && bus->add_ai("emma").ok, "the bus");
    auto bridge = std::make_unique<OutsideBridge>(
        bridge_store, [&](const BridgeReceiveRequest& r) { return bus->receive_bridge(r); });
    auto hooks = std::make_unique<BusHooks>();
    (void)hooks->configure(kEmma, 0);
    std::uint64_t g = started(*hooks, 0);
    auto apply = [&](const InboundMail& m) { return bridge->receive(m); };
    const HookDeliverResult first = hooks->deliver("emma", g, kMail, apply, 1);
    check(first.answer == HookAnswer::Acknowledge && first.result.kind == InboundResult::Kind::Applied, "applied");
    // The crash: every object goes, the stores stay, the hook comes again with the same message.
    hooks.reset();
    bridge = std::make_unique<OutsideBridge>(
        bridge_store, [&](const BridgeReceiveRequest& r) { return bus->receive_bridge(r); });
    hooks = std::make_unique<BusHooks>();
    (void)hooks->configure(kEmma, 2);
    g = started(*hooks, 2);
    const HookDeliverResult again = hooks->deliver("emma", g, kMail, apply, 3);
    check(again.answer == HookAnswer::Acknowledge && again.result.kind == InboundResult::Kind::Duplicate,
          "redelivered: a duplicate, acknowledged");
    int copies = 0;
    for (const auto& m : bus->snapshot().messages) copies += m.subject == "hello" ? 1 : 0;
    check(copies == 1, "applied once");
    HookDelivery bad = kMail;
    bad.id = "1796003830025-0";
    bad.from = "nexus/rowan";
    const HookDeliverResult refused = hooks->deliver("emma", g, bad, apply, 4);
    check(refused.result.kind == InboundResult::Kind::Refused && refused.answer == HookAnswer::Acknowledge,
          "a sender with '/' is refused for good and acknowledged, never left to block the inbox (v1 BusInbox)");
}

}  // namespace

int main() {
    test_command();
    test_loopback();
    test_frame();
    test_mapping();
    test_refused_wait();
    test_start_claim_deliver();
    test_refusal_backoff_and_claim_gate();
    test_failures_said_once();
    test_parked();
    test_mark_missing();
    test_release();
    test_readdress_waits_for_old_hook();
    test_stale_generation_ignored();
    test_real_bridge();
    std::printf("app_bus_hooks_test: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed == 0 ? 0 : 1;
}
