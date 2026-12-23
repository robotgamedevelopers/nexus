// Swap row 3.10 (t-sp-upgrade-keeps): the rig the queued-swap drain tests and walk share (daemon_drain_test.cpp,
// queued_swap_walk.cpp): the real Daemon and Supervisor on a fake clock, a scripted application peer, a headless window,
// and the record on files under the given directory. No real time, no sockets, no processes.
#pragma once

#include <cstdint>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <vector>

#include "boot/boot.h"
#include "interface/interface.h"
#include "rescue/rescue.h"
#include "supervisor/daemon.h"
#include "supervisor/supervisor.h"
#include "window/internal.h"

namespace daemon_drain {

using namespace nexus::core;
using platform::Code;
namespace fs = std::filesystem;

inline void need(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

inline void need_ok(const platform::Status& s, const char* what) {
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
// (core/supervisor/peer.cpp: Code::busy, "server refused drain: <its reason>"), or hands over when `accept`.
class RefusingPeer : public supervisor::AppPeer {
public:
    std::string refusal = "draining: work is still running (an open turn or a background agent)";
    bool accept = false;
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
        if (accept) return {};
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

    // With queue, `c` is queued in swap.next from the start.
    explicit Rig(const std::string& dir, bool queue = true)
        : root(fs::absolute(dir).string()), store(root), options(headless()),
          sup(root, store, held, peer, clock, options, verifier) {
        fs::remove_all(root);
        fs::create_directories(root);
        a = place("a");
        supervisor::SupervisorRecord rec;
        rec.last_good = a;
        need_ok(store.save(rec), "save the record");
        c = place("c");
        if (queue) publish(c);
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
    void publish(const std::string& id) {
        const std::string text = id + "\n";
        need_ok(platform::durable_replace(root + "/swap.next", text.data(), text.size()), "queue the swap");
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

}  // namespace daemon_drain
