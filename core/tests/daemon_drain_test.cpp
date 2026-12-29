// Swap row 3.10 (t-sp-upgrade-keeps), core's half: a queued swap does not wait for ever on a server that refuses its
// drain. The daemon asks again while the server waits for open work (core/supervisor/daemon.cpp take_queued_swap,
// once a second), but it gives the swap up, cutting nothing, when the server says its drain was withdrawn, and it
// gives up by itself once a drain has been refused for longer than v1.0.80's handover waited.
//
// v1.0.80: a draining server withdraws its drain when work outlasts kDrainMs (10 minutes, src/server/drain.h:33) and
// serves on; the handover that asked is deferred, never retried by itself (src/server/handover.cpp:1210-1228, exit
// kExitDeferred = 6, handover.h:50), and the handover's own wait is kDrainMs + 30 s (kDrainWaitMs, handover.h:69).
//
// Unit test: a fake clock, a fake application peer whose drain answers are scripted, a headless window, and the record
// on files in the test's own working directory. No real time, no sockets, no processes.
//
// Two cases, chosen by the argument (withdrawn, refused-wait), each its own CTest. Each states core behaviour v2 lacks
// yet at one expected point (expect_v1): there, and only there, main prints "core-daemon-drain <case>: EXPECTED-FAIL
// row 3.10", which the test's PASS_REGULAR_EXPRESSION matches. Every other check is a hard failure that prints no
// such line.
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

#include "boot/boot.h"
#include "interface/interface.h"
#include "rescue/rescue.h"
#include "supervisor/daemon.h"
#include "supervisor/supervisor.h"
#include "window/internal.h"

using namespace nexus::core;
using platform::Code;
namespace fs = std::filesystem;

namespace {

// v1.0.80 src/server/drain.h:33 and src/server/handover.h:69.
constexpr std::int64_t kV1DrainMs = 10 * 60 * 1000;
constexpr std::int64_t kV1DrainWaitMs = kV1DrainMs + 30'000;

// Thrown only by expect_v1, at a case's single expected point.
struct V1NotMet {};

void expect_v1(bool met) {
    if (!met) throw V1NotMet{};
}

void need(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

void need_ok(const platform::Status& s, const char* what) {
    if (!s.ok()) throw std::runtime_error(std::string(what) + ": " + s.what);
}

class FakeClock : public boot::Clock {
public:
    std::int64_t now = 50000;
    std::int64_t now_ms() override { return now; }
    void sleep_ms(int ms) override { now += ms; }
};

class AcceptAll : public supervisor::PackageVerifier {
public:
    platform::Status verify(const std::string&, const supervisor::AppPackage&) override { return {}; }
};

class NoHeld : public supervisor::HeldHost {
public:
    std::vector<std::string> list_held() const override { return {}; }
    platform::Status lend_to(supervisor::PairId) override { return {}; }
    platform::Status activate(supervisor::PairId) override { return {}; }
    void revoke(supervisor::PairId) override {}
};

// Healthy pairs whose server refuses every drain with `refusal`, as ProcessPeer reports a server's refusal
// (core/supervisor/peer.cpp: Code::busy, "server refused drain: <its reason>").
class RefusingPeer : public supervisor::AppPeer {
public:
    std::string refusal = "waiting for alpha (an open turn)";
    int drains = 0;
    int starts = 0;
    std::vector<supervisor::AppEvent> inbox;
    std::vector<supervisor::PairId> live;

    platform::Status start_pair(supervisor::PairId pair, const std::string&, const std::string&,
                                const std::vector<std::uint8_t>&) override {
        ++starts;
        live.push_back(pair);
        for (auto role : {supervisor::AppRole::server, supervisor::AppRole::window}) {
            push(pair, role, supervisor::AppEvent::Kind::hello);
            push(pair, role, supervisor::AppEvent::Kind::ready);
        }
        push(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::self_check_passed);
        supervisor::AppEvent surface{};
        surface.pair = pair;
        surface.role = supervisor::AppRole::window;
        surface.kind = supervisor::AppEvent::Kind::surface_frame;
        surface.surface_handle = 100 + pair;
        inbox.push_back(surface);
        return {};
    }
    platform::Status stop_pair(supervisor::PairId pair) override {
        for (auto it = live.begin(); it != live.end(); ++it) {
            if (*it == pair) {
                live.erase(it);
                break;
            }
        }
        return {};
    }
    platform::Status request_handover(supervisor::PairId, std::vector<std::uint8_t>& out) override {
        out.clear();
        ++drains;
        if (refusal.empty()) return {};
        return {Code::busy, 0, "server refused drain: " + refusal};
    }
    platform::Status request_pair_handover(supervisor::PairId pair, std::vector<std::uint8_t>& server,
                                           std::vector<std::uint8_t>& window) override {
        window.clear();
        return request_handover(pair, server);
    }
    void send_frame_tick(supervisor::PairId, std::uint64_t) override {}
    void switch_presentation(supervisor::PairId, std::uint64_t, std::uint64_t) override {}
    void set_idle(supervisor::PairId, bool) override {}
    void poll_events(std::vector<supervisor::AppEvent>& out) override {
        for (supervisor::PairId pair : live) {
            push(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::heartbeat);
            push(pair, supervisor::AppRole::window, supervisor::AppEvent::Kind::heartbeat);
        }
        out.swap(inbox);
        inbox.clear();
    }
    void push(supervisor::PairId pair, supervisor::AppRole role, supervisor::AppEvent::Kind kind) {
        supervisor::AppEvent ev{};
        ev.pair = pair;
        ev.role = role;
        ev.kind = kind;
        ev.version = supervisor::SchemaVersion{1, 0};
        inbox.push_back(ev);
    }
};

struct Rig {
    std::string root;
    FakeClock clock;
    AcceptAll verifier;
    NoHeld held;
    RefusingPeer peer;
    supervisor::FileRecordStore store;
    supervisor::Options options;
    supervisor::Supervisor sup;
    rescue::DisplayRuntime runtime;
    std::string a;
    std::string c;

    explicit Rig(const std::string& dir)
        : root(fs::absolute(dir).string()), store(root), options(headless()),
          sup(root, store, held, peer, clock, options, verifier) {
        fs::remove_all(root);
        fs::create_directories(root);
        a = place("a");
        supervisor::SupervisorRecord rec;
        rec.last_good = a;
        need_ok(store.save(rec), "save the record");
        c = place("c");
        const std::string text = c + "\n";
        need_ok(platform::durable_replace(root + "/swap.next", text.data(), text.size()), "queue the swap");
        window::WindowOptions wopts{};
        wopts.headless = true;
        wopts.rescue_width_px = 320;
        wopts.rescue_height_px = 200;
        need_ok(runtime.open(wopts, 3, window::make_headless_backend_host()), "open the headless window");
    }
    static supervisor::Options headless() {
        supervisor::Options o;
        o.headless = true;
        o.probation_ms = 2000;
        return o;
    }
    std::string place(const std::string& tag) {
        supervisor::AppPackage pkg;
        pkg.server_bytes = "server-" + tag;
        pkg.window_bytes = "window-" + tag;
        std::string id;
        need_ok(supervisor::place_package(root, store, verifier, pkg, id), "place a build");
        return id;
    }
    supervisor::Daemon daemon() {
        supervisor::DaemonOptions d;
        d.root = root;
        return supervisor::Daemon(d, sup, peer, runtime, clock, nullptr);
    }
    // One daemon step a second for `ms`.
    void run_for(supervisor::Daemon& daemon, std::int64_t ms) {
        for (std::int64_t at = 0; at < ms; at += 1000) {
            clock.now += 1000;
            daemon.step();
        }
    }
    bool serving_a() const {
        const auto snap = sup.snapshot();
        return snap.phase == supervisor::Phase::running && snap.last_good == a && snap.candidate.empty();
    }
    bool queue_empty() const { return !fs::exists(root + "/swap.next") && !fs::exists(root + "/swap.inflight"); }
};

// While the server waits for open work the daemon asks again; once the server says its drain was withdrawn, the queued
// swap is given up: not asked again, the running build kept, the target not shunned (deferred is not its fault).
void case_withdrawn() {
    Rig rig("withdrawn");
    supervisor::Daemon daemon = rig.daemon();
    daemon.start();
    for (int i = 0; i < 4; ++i) {
        rig.clock.now += 100;
        daemon.step();
    }
    need(rig.peer.drains >= 1, "the queued swap asked for a drain");
    need(rig.serving_a(), "the running build serves");
    need(fs::exists(rig.root + "/swap.inflight"), "the swap is claimed");

    // Waiting on an open turn: asked again, about once a second.
    const int asked = rig.peer.drains;
    rig.run_for(daemon, 5000);
    need(rig.peer.drains >= asked + 4, "a busy drain is asked again about once a second");
    need(rig.serving_a() && fs::exists(rig.root + "/swap.inflight"), "the claim stands while the server waits");

    // The server withdraws its drain: the swap is deferred, once.
    rig.peer.refusal = std::string(interface::kDrainWithdrawn) +
                       ": work was still running when its deadline passed (alpha (an open turn)), so this build serves "
                       "on; nothing was cut";
    rig.run_for(daemon, 2000);
    const int at_withdrawal = rig.peer.drains;
    expect_v1(rig.queue_empty());
    rig.run_for(daemon, 60'000);
    need(rig.peer.drains == at_withdrawal, "a deferred swap is not asked again");
    need(rig.serving_a(), "the running build serves on");
    need(!rig.sup.is_shunned(rig.c), "the target is not shunned");
    need(rig.peer.starts == 1, "no candidate was started");
}

// A window that holds files the swap would lose is waited for, however long: past v1's wait for a server the claim still
// stands, and the swap goes once they are sent.
void case_window_holds() {
    Rig rig("window-holds");
    rig.peer.refusal = std::string(interface::kWindowHolds);
    supervisor::Daemon daemon = rig.daemon();
    daemon.start();
    for (int i = 0; i < 4; ++i) {
        rig.clock.now += 100;
        daemon.step();
    }
    need(rig.peer.drains >= 1, "the queued swap asked");
    rig.run_for(daemon, 3 * kV1DrainWaitMs);
    need(!rig.queue_empty() && rig.serving_a() && rig.peer.starts == 1, "it waits, and the running build serves");
    rig.peer.refusal.clear();
    rig.run_for(daemon, 2000);
    need(rig.peer.starts == 2, "and goes once nothing is held");
}

// A server that never says withdrawn (an older build) still does not hold a queued swap for ever: the daemon stops
// asking once its drain has been refused for longer than v1's handover waited (kDrainMs + 30 s).
void case_refused_wait() {
    Rig rig("refused-wait");
    supervisor::Daemon daemon = rig.daemon();
    daemon.start();
    for (int i = 0; i < 4; ++i) {
        rig.clock.now += 100;
        daemon.step();
    }
    need(rig.peer.drains >= 1, "the queued swap asked for a drain");
    rig.run_for(daemon, kV1DrainWaitMs - 5000);
    need(fs::exists(rig.root + "/swap.inflight") && rig.serving_a(), "inside v1's wait the claim stands");
    rig.run_for(daemon, 10'000);
    const int at_give_up = rig.peer.drains;
    expect_v1(rig.queue_empty());
    rig.run_for(daemon, 60'000);
    need(rig.peer.drains == at_give_up, "a deferred swap is not asked again");
    need(rig.serving_a(), "the running build serves on");
    need(!rig.sup.is_shunned(rig.c), "the target is not shunned");
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: core_daemon_drain_test <withdrawn|refused-wait|window-holds>\n";
        return 2;
    }
    const std::string which = argv[1];
    try {
        if (which == "withdrawn") case_withdrawn();
        else if (which == "refused-wait") case_refused_wait();
        else if (which == "window-holds") case_window_holds();
        else {
            std::cerr << "unknown case\n";
            return 2;
        }
        std::cout << "core-daemon-drain " << which << ": PASS\n";
        return 0;
    } catch (const V1NotMet&) {
        std::cout << "core-daemon-drain " << which << ": EXPECTED-FAIL row 3.10\n";
        return 1;
    } catch (const std::exception& ex) {
        std::cerr << "core-daemon-drain " << which << ": FAIL: " << ex.what() << "\n";
        return 1;
    } catch (...) {
        std::cerr << "core-daemon-drain " << which << ": FAIL: unknown exception\n";
        return 1;
    }
}
