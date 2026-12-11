// Trace walk for LiveSwap.tla. A fake clock and a fake peer: begin, the check, one hold
// that stays in probation, then promotion. Build ids are the model's "b" (the candidate);
// the last-known-good is not a model constant. --faulty-earlypromote keeps that prefix
// through the hold and appends a record that claims promotion with held = FALSE. Promote
// is enabled because the hold already set held, and it sets held' = TRUE, so Matches
// fails. The caller does not promote early; the lie is only in the trace record.
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

#include "supervisor/live_swap.h"
#include "walk.h"

using namespace nexus::core;
namespace fs = std::filesystem;

namespace {

class WalkClock : public boot::Clock {
public:
    std::int64_t now = 10000;
    std::int64_t now_ms() override { return now; }
    void sleep_ms(int ms) override { now += ms; }
};

class NoHeld : public supervisor::HeldHost {
public:
    std::vector<std::string> list_held() const override { return {}; }
    platform::Status lend_to(supervisor::PairId) override { return {}; }
    platform::Status activate(supervisor::PairId) override { return {}; }
    void revoke(supervisor::PairId) override {}
};

class AcceptAll : public supervisor::PackageVerifier {
public:
    platform::Status verify(const std::string&, const supervisor::AppPackage&) override { return {}; }
};

struct Started {
    bool alive = true;
};

class Peer : public supervisor::AppPeer {
public:
    std::map<supervisor::PairId, Started> live;
    std::vector<supervisor::AppEvent> inbox;

    platform::Status start_pair(supervisor::PairId pair, const std::string&, const std::string&,
                                const std::vector<std::uint8_t>&) override {
        live[pair] = Started{};
        return {};
    }
    platform::Status stop_pair(supervisor::PairId pair) override {
        live.erase(pair);
        return {};
    }
    platform::Status request_handover(supervisor::PairId, std::vector<std::uint8_t>& out) override {
        out.clear();
        return {};
    }
    void send_frame_tick(supervisor::PairId, std::uint64_t) override {}
    void switch_presentation(supervisor::PairId, std::uint64_t, std::uint64_t) override {}
    void set_idle(supervisor::PairId, bool) override {}
    void poll_events(std::vector<supervisor::AppEvent>& out) override {
        out.swap(inbox);
        inbox.clear();
    }
    bool pair_alive(supervisor::PairId pair) const override {
        auto it = live.find(pair);
        return it != live.end() && it->second.alive;
    }
    void push(supervisor::PairId pair, supervisor::AppRole role, supervisor::AppEvent::Kind kind, std::uint64_t surf) {
        supervisor::AppEvent ev;
        ev.pair = pair;
        ev.role = role;
        ev.kind = kind;
        ev.version = supervisor::SchemaVersion{1, 0};
        ev.surface_handle = surf;
        inbox.push_back(ev);
    }
    void pass_check(supervisor::PairId pair, std::uint64_t surf) {
        push(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::hello, 0);
        push(pair, supervisor::AppRole::window, supervisor::AppEvent::Kind::hello, 0);
        push(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::self_check_passed, 0);
        push(pair, supervisor::AppRole::server, supervisor::AppEvent::Kind::ready, 0);
        push(pair, supervisor::AppRole::window, supervisor::AppEvent::Kind::ready, 0);
        push(pair, supervisor::AppRole::window, supervisor::AppEvent::Kind::surface_frame, surf);
    }
};

std::string rec(const char* op, const char* phase, bool held, bool promoted, bool bricked, const char* cand) {
    return std::string("[op |-> \"") + op + "\", phase |-> \"" + phase + "\", held |-> " + (held ? "TRUE" : "FALSE") +
           ", promoted |-> " + (promoted ? "TRUE" : "FALSE") + ", bricked |-> " + (bricked ? "TRUE" : "FALSE") +
           ", cand |-> \"" + cand + "\"]";
}

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "earlypromote") {
        std::fprintf(stderr, "unknown fault %s\n", args.faulty.c_str());
        return 2;
    }

    const std::string root = fs::absolute("live-swap-walk").string();
    fs::remove_all(root);
    WalkClock clock;
    AcceptAll verifier;
    NoHeld held;
    Peer peer;
    supervisor::FileRecordStore store(root);
    supervisor::Options options;
    options.probation_ms = 2000;
    options.heartbeat_timeout_ms = 5000;
    options.check_timeout_ms = 10000;
    supervisor::Supervisor sup(root, store, held, peer, clock, options, verifier);

    auto place = [&](const std::string& tag) {
        supervisor::AppPackage pkg;
        pkg.server_bytes = "server-" + tag;
        pkg.window_bytes = "window-" + tag;
        std::string id;
        if (!supervisor::place_package(root, store, verifier, pkg, id).ok()) {
            std::fprintf(stderr, "place %s failed\n", tag.c_str());
            std::exit(1);
        }
        return id;
    };
    const std::string lkg = place("lkg");
    supervisor::SupervisorRecord saved;
    saved.last_good = lkg;
    if (!store.save(saved).ok() || !sup.start().ok()) {
        std::fprintf(stderr, "start failed\n");
        return 1;
    }
    peer.pass_check(sup.snapshot().last_good_pair, 100);
    if (!sup.step().ok()) return 1;
    sup.on_frame_tick();
    if (sup.snapshot().phase != supervisor::Phase::running) {
        std::fprintf(stderr, "last-known-good did not reach running\n");
        return 1;
    }

    std::vector<std::string> records;
    records.push_back(rec("init", "idle", false, false, false, "none"));

    const std::string cand = place("cand");
    supervisor::LiveSwap live;
    if (!live.begin(sup, cand).ok() || sup.snapshot().phase != supervisor::Phase::checking) {
        std::fprintf(stderr, "begin did not enter checking\n");
        return 1;
    }
    records.push_back(rec("begin", "checking", false, false, false, "b"));

    peer.pass_check(sup.snapshot().candidate_pair, 501);
    if (!live.poll(sup).ok() || sup.snapshot().phase != supervisor::Phase::probation) {
        std::fprintf(stderr, "check did not enter probation (%d)\n", static_cast<int>(sup.snapshot().phase));
        return 1;
    }
    records.push_back(rec("check_pass", "probation", false, false, false, "b"));

    clock.now += 1000;
    if (!live.poll(sup).ok() || sup.snapshot().phase != supervisor::Phase::probation ||
        sup.snapshot().last_good != lkg) {
        std::fprintf(stderr, "hold did not stay in probation\n");
        return 1;
    }
    records.push_back(rec("hold", "probation", true, false, false, "b"));

    if (args.faulty == "earlypromote") {
        records.push_back(rec("promote", "running", false, true, false, "b"));
    } else {
        clock.now += 1000;
        if (!live.poll(sup).ok() || live.outcome() != supervisor::LiveSwapOutcome::promoted ||
            sup.snapshot().phase != supervisor::Phase::running || sup.snapshot().last_good != cand) {
            std::fprintf(stderr, "promote did not take the candidate\n");
            return 1;
        }
        records.push_back(rec("promote", "running", true, true, false, "b"));
    }

    if (!walk::write(args.out, "LiveSwapTraceData", records, "")) return 1;
    return 0;
}
