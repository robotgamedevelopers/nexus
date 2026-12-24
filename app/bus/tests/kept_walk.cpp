// Seeded walk of the real BusEngine over a store that sometimes refuses a commit, sometimes conflicts and is sometimes
// written by another, for app/bus/models/AppBusKeptTrace.tla: after every step what the store holds, what the bus says it
// holds, and a snapshot taken earlier as it read then and as it reads now.
//
//   app_bus_kept_walk SEED STEPS OUT.tla [--faulty-stale]
//
// --faulty-stale gives the bus a store that does not say it was written by another: the trace check must refuse it.
#include "bus.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

class WalkStore final : public StoreBackend {
public:
    MemoryStoreBackend inner;
    bool refuse_next = false;
    bool refused = false;
    bool stale = false;
    std::uint64_t said = 0;  // with `stale`: the version after the bus's own last commit
    Status load(StoredState& out) override { return inner.load(out); }
    Status commit(std::uint64_t v, const StoredState& next) override { return inner.commit(v, next); }
    bool supports_keyed() const override { return true; }
    bool peek_keyed_version(std::uint64_t& out) const override {
        if (!inner.peek_keyed_version(out)) return false;
        if (stale && said != 0) out = said;
        return true;
    }
    Status load_keyed(KeyedSnapshot& out) override { return inner.load_keyed(out); }
    Status commit_keyed(std::uint64_t v, const KeyedDelta& d) override {
        std::uint64_t made = 0;
        return commit_keyed_versioned(v, d, made);
    }
    Status commit_keyed_versioned(std::uint64_t v, const KeyedDelta& d, std::uint64_t& out) override {
        out = 0;
        if (refuse_next) {
            refuse_next = false;
            refused = true;
            return Status::Refused("store_io", "injected disk error", "retry");
        }
        const Status st = inner.commit_keyed_versioned(v, d, out);
        if (st.ok) said = out;
        return st;
    }
};

class Sink final : public WakeSink {
public:
    std::mt19937* rng = nullptr;
    WakeDeliveryOutcome deliver(const WakeDeliveryRequest&) override {
        const auto pick = (*rng)() % 4;
        if (pick == 0) return {WakeDeliveryOutcome::Kind::FailedStart, {}, "down"};
        if (pick == 1) return {WakeDeliveryOutcome::Kind::BusyRetryLater, {}, "busy"};
        return {WakeDeliveryOutcome::Kind::AcceptedInTurn, "vt", {}};
    }
    ReconcileProbe probe_attempt(std::uint64_t, std::uint64_t, const std::string&) override {
        return ReconcileProbe::ConfirmedNotAccepted;
    }
};

// Records as numbers: each key its number, each different encoding of it the next version.
class Names {
public:
    std::string set_of(const std::map<std::string, std::string>& records) {
        std::string out;
        for (const auto& [key, bytes] : records) {
            const auto k = keys_.emplace(key, keys_.size() + 1).first->second;
            auto& versions = versions_[key];
            const auto v = versions.emplace(bytes, versions.size() + 1).first->second;
            out += (out.empty() ? "<<" : ", <<") + std::to_string(k) + ", " + std::to_string(v) + ">>";
        }
        return "{" + out + "}";
    }

private:
    std::map<std::string, std::size_t> keys_;
    std::map<std::string, std::map<std::string, std::size_t>> versions_;
};

std::map<std::string, std::string> records_of(const BusState& st) {
    std::map<std::string, std::string> out;
    for (const auto& m : st.messages) out["m/" + m.id] = encode_message(m);
    for (const auto& w : st.wakes) out["w/" + w.id] = encode_wake(w);
    for (const auto& b : st.board) out["b/" + b.id] = encode_board_note(b);
    for (const auto& id : *st.seen_upstream_ids) out["s/" + id] = "1";
    return out;
}

std::map<std::string, std::string> records_of(const KeyedSnapshot& snap) {
    std::map<std::string, std::string> out;
    for (const auto& kv : snap.messages) out["m/" + kv.first] = kv.second;
    for (const auto& kv : snap.wakes) out["w/" + kv.first] = kv.second;
    for (const auto& kv : snap.board) out["b/" + kv.first] = kv.second;
    for (const auto& id : snap.seen) out["s/" + id] = "1";
    return out;
}

int run(std::uint32_t seed, int steps, const char* path, bool faulty_stale) {
    std::mt19937 rng(seed);
    WalkStore store;
    store.stale = faulty_stale;
    ManualClock clock(1'796'000'000'000ull);
    BuiltinSecretScanner scanner;
    Sink sink;
    sink.rng = &rng;
    BusEngine bus(store, clock, scanner, sink);
    if (!bus.init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok || !bus.add_ai("a").ok || !bus.add_ai("b").ok) return 1;
    std::uint64_t sessions[2] = {0, 0};
    if (!bus.open_session("a", sessions[0], {}, "local", true).ok || !bus.open_session("b", sessions[1], {}, "local", true).ok)
        return 1;
    Names names;
    BusState held = bus.snapshot();
    std::string saw = names.set_of(records_of(held));
    std::vector<std::string> notes, records;
    int refusals = 0, outside = 0, held_over_change = 0;
    const auto record = [&](const char* op) {
        KeyedSnapshot snap;
        if (!store.inner.load_keyed(snap).ok) return false;
        const std::string in_store = names.set_of(records_of(snap));
        if (in_store != saw) ++held_over_change;
        records.push_back(std::string("[op |-> \"") + op + "\", store |-> " + in_store + ", kept |-> " +
                          names.set_of(records_of(bus.snapshot())) + ", saw |-> " + saw + ", reads |-> " +
                          names.set_of(records_of(held)) + "]");
        return true;
    };
    if (!record("start")) return 1;
    for (int i = 0; i < steps; ++i) {
        const std::size_t who = rng() % 2;
        const std::string ai = who == 0 ? "a" : "b", other = who == 0 ? "b" : "a";
        const unsigned op = rng() % 14;
        store.refused = false;
        if (rng() % 8 == 0) store.refuse_next = true;
        else if (rng() % 8 == 0) store.inner.inject_conflict_once();
        if (op < 3) {
            (void)bus.send(SendRequest{sessions[who], {}, other, "s", "b" + std::to_string(i), {}, {}});
        } else if (op < 6) {
            (void)bus.dispatch_all();
        } else if (op < 8) {
            clock.advance(5 * 60'000);
            (void)bus.tick();
        } else if (op == 8) {
            const auto rc = bus.schedule(ScheduleRequest{sessions[who], ai, ai, "w", "w", {}, {}, "5m", "k" + std::to_string(rng() % 2)});
            (void)rc;
        } else if (op == 9) {
            BoardPostRequest req;
            req.author_ai = ai;
            req.text = "n";
            const auto rc = bus.board_post(req);
            if (rc.status.ok) notes.push_back(rc.id);
        } else if (op == 10 && !notes.empty()) {
            (void)bus.board_take(ai, notes[rng() % notes.size()]);
        } else if (op == 11) {
            (void)bus.set_duty(ai, rng() % 2 == 0 ? Duty::Off : Duty::On, {}, {}, sessions[who]);
        } else if (op == 12) {
            // Another writer: a note put straight into the store, its meta as it was.
            store.refuse_next = false;
            KeyedSnapshot snap;
            if (!store.inner.load_keyed(snap).ok) return 1;
            BoardNote n;
            n.id = "nb-outside-" + std::to_string(i);
            n.author_ai = "a";
            n.posted_at_ms = clock.now_ms();
            n.text = "from outside";
            KeyedDelta d;
            d.meta_bytes = snap.meta_bytes;
            d.board_puts[n.id] = encode_board_note(n);
            if (!store.inner.commit_keyed(snap.meta_version, d).ok && !store.inner.commit_keyed(snap.meta_version, d).ok) return 1;
            ++outside;
        } else {
            held = bus.snapshot();
            saw = names.set_of(records_of(held));
        }
        store.refuse_next = false;
        // A dispatch is two commits, and only the second may have been refused: its first one stands.
        const bool nothing = store.refused && (op < 3 || (op > 5 && op < 12));
        refusals += nothing ? 1 : 0;
        if (!record(nothing ? "refused" : "step")) return 1;
    }
    if (!faulty_stale && (refusals < 5 || outside < 5 || held_over_change < 20)) {
        std::fprintf(stderr, "the walk did not reach what it is for: %d refusals, %d outside writes, %d steps with an old copy\n",
                     refusals, outside, held_over_change);
        return 3;
    }
    std::FILE* f = std::fopen(path, "wb");
    if (!f) return 1;
    std::fprintf(f, "---- MODULE AppBusKeptTraceData ----\nEXTENDS Sequences, Integers\nTrace == <<\n");
    for (std::size_t i = 0; i < records.size(); ++i)
        std::fprintf(f, "  %s%s\n", records[i].c_str(), i + 1 < records.size() ? "," : "");
    std::fprintf(f, ">>\n====\n");
    if (std::fclose(f) != 0) return 1;
    std::printf("records %zu\n", records.size() - 1);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const bool faulty = argc == 5 && std::strcmp(argv[4], "--faulty-stale") == 0;
    if (argc != 4 && !faulty) return 2;
    return run(static_cast<std::uint32_t>(std::strtoul(argv[1], nullptr, 10)), std::atoi(argv[2]), argv[3], faulty);
}
