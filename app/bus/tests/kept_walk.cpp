// Seeded walk of the real BusEngine over a store that sometimes refuses a commit, sometimes conflicts and is sometimes
// written by another, for app/bus/models/AppBusKeptTrace.tla: everything the bus asks of the store, in order, with what
// it wrote or wanted to write; and after every step what the bus says it holds and what a snapshot taken earlier reads.
//
//   app_bus_kept_walk SEED STEPS OUT.tla [--faulty-stale]
//
// --faulty-stale gives the bus a store that does not say it was written by another: the trace check must refuse it.
#include "bus.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <random>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::bus;

using Held = std::map<std::string, std::string>;  // a record's key -> its bytes

Held records_of(const BusState& st) {
    Held out;
    for (const auto& m : st.messages) out["m/" + m.id] = encode_message(m);
    for (const auto& w : st.wakes) out["w/" + w.id] = encode_wake(w);
    for (const auto& b : st.board) out["b/" + b.id] = encode_board_note(b);
    return out;
}

Held records_of(const KeyedSnapshot& snap) {
    Held out;
    for (const auto& kv : snap.messages) out["m/" + kv.first] = kv.second;
    for (const auto& kv : snap.wakes) out["w/" + kv.first] = kv.second;
    for (const auto& kv : snap.board) out["b/" + kv.first] = kv.second;
    return out;
}

class WalkStore final : public StoreBackend {
public:
    MemoryStoreBackend inner;
    std::function<void(const char* op, const Held& goal)> say;
    bool refuse_next = false;
    bool stale = false;
    std::uint64_t said = 0;  // with `stale`: the version after the bus's own last commit
    int refusals = 0, loads = 0;

    Held now() {
        KeyedSnapshot snap;
        return inner.load_keyed(snap).ok ? records_of(snap) : Held{};
    }
    Status load(StoredState& out) override { return inner.load(out); }
    Status commit(std::uint64_t v, const StoredState& next) override { return inner.commit(v, next); }
    bool supports_keyed() const override { return true; }
    bool peek_keyed_version(std::uint64_t& out) const override {
        if (!inner.peek_keyed_version(out)) return false;
        if (stale && said != 0) out = said;
        return true;
    }
    Status load_keyed(KeyedSnapshot& out) override {
        const Status st = inner.load_keyed(out);
        ++loads;
        if (say) say("load", {});
        return st;
    }
    Status commit_keyed(std::uint64_t v, const KeyedDelta& d) override {
        std::uint64_t made = 0;
        return commit_keyed_versioned(v, d, made);
    }
    Status commit_keyed_versioned(std::uint64_t v, const KeyedDelta& d, std::uint64_t& out) override {
        out = 0;
        Held goal = now();
        for (const auto& kv : d.msg_puts) goal["m/" + kv.first] = kv.second;
        for (const auto& kv : d.wake_puts) goal["w/" + kv.first] = kv.second;
        for (const auto& kv : d.board_puts) goal["b/" + kv.first] = kv.second;
        for (const auto& id : d.msg_dels) goal.erase("m/" + id);
        for (const auto& id : d.wake_dels) goal.erase("w/" + id);
        for (const auto& id : d.board_dels) goal.erase("b/" + id);
        Status st = Status::Refused("store_io", "injected disk error", "retry");
        if (!refuse_next) st = inner.commit_keyed_versioned(v, d, out);
        refuse_next = false;
        if (st.ok) said = out;
        else ++refusals;
        // What the store holds after a commit is read back, not what the bus meant.
        if (say) say(st.ok ? "commit" : "refused", st.ok ? now() : goal);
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

// Records as the model has them: each key a number, each different encoding of it the next value.
class Names {
public:
    // Written when the walk is over and every key is known.
    std::string function_of(const Held& records) {
        std::vector<std::string> values(keys_.size(), "\"-\"");
        for (const auto& [key, bytes] : records) values[keys_.at(key) - 1] = "\"v" + std::to_string(versions_.at(key).at(bytes)) + "\"";
        std::string out;
        for (const auto& v : values) out += (out.empty() ? "" : ", ") + v;
        return "<<" + out + ">>";
    }
    void learn(const Held& records) {
        for (const auto& [key, bytes] : records) {
            keys_.emplace(key, keys_.size() + 1);
            auto& versions = versions_[key];
            most_ = std::max(most_, versions.emplace(bytes, versions.size() + 1).first->second);
        }
    }
    std::size_t keys() const { return keys_.size(); }
    std::size_t most() const { return most_; }

private:
    std::map<std::string, std::size_t> keys_;
    std::map<std::string, std::map<std::string, std::size_t>> versions_;
    std::size_t most_ = 1;
};

struct Event {
    std::string op;
    Held goal, kept, reads;
};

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
    // The trace begins with an empty store and a bus that keeps nothing: the bus started again over it.
    BusEngine walked(store, clock, scanner, sink);
    std::vector<Event> events;
    store.say = [&](const char* op, const Held& goal) { events.push_back({op, goal, {}, {}}); };
    BusState held;
    bool holding = false;
    std::vector<std::string> notes;
    int outside = 0, old_copy = 0;
    const auto view = [&] {
        Held kept = records_of(walked.snapshot());
        Held reads = records_of(held);
        if (holding && reads != kept) ++old_copy;
        events.push_back({"view", {}, std::move(kept), std::move(reads)});
    };
    view();
    for (int i = 0; i < steps; ++i) {
        const std::size_t who = rng() % 2;
        const std::string ai = who == 0 ? "a" : "b", other = who == 0 ? "b" : "a";
        const unsigned op = rng() % 14;
        if (rng() % 8 == 0) store.refuse_next = true;
        else if (rng() % 8 == 0) store.inner.inject_conflict_once();
        if (op < 3) {
            (void)walked.send(SendRequest{sessions[who], {}, other, "s", "b" + std::to_string(i), {}, {}});
        } else if (op < 6) {
            (void)walked.dispatch_all();
        } else if (op < 8) {
            clock.advance(5 * 60'000);
            (void)walked.tick();
        } else if (op == 8) {
            const auto rc = walked.schedule(ScheduleRequest{sessions[who], ai, ai, "w", "w", {}, {}, "5m", "k" + std::to_string(rng() % 2)});
            (void)rc;
        } else if (op == 9) {
            BoardPostRequest req;
            req.author_ai = ai;
            req.text = "n";
            const auto rc = walked.board_post(req);
            if (rc.status.ok) notes.push_back(rc.id);
        } else if (op == 10 && !notes.empty()) {
            (void)walked.board_take(ai, notes[rng() % notes.size()]);
        } else if (op == 11) {
            (void)walked.set_duty(ai, rng() % 2 == 0 ? Duty::Off : Duty::On, {}, {}, sessions[who]);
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
            store.say("outside", store.now());
        } else {
            held = walked.snapshot();
            holding = true;
            events.push_back({"take", {}, {}, {}});
        }
        store.refuse_next = false;
        view();
    }
    if (!faulty_stale && (store.refusals < 5 || outside < 5 || old_copy < 20)) {
        std::fprintf(stderr, "the walk did not reach what it is for: %d refusals, %d outside writes, %d steps with an old copy\n",
                     store.refusals, outside, old_copy);
        return 3;
    }
    Names names;
    for (const auto& e : events) {
        names.learn(e.goal);
        names.learn(e.kept);
        names.learn(e.reads);
    }
    std::vector<std::string> records;
    for (const auto& e : events) {
        std::string rec = "[op |-> \"" + e.op + "\"";
        if (e.op == "commit" || e.op == "refused" || e.op == "outside") rec += ", goal |-> " + names.function_of(e.goal);
        if (e.op == "view") rec += ", kept |-> " + names.function_of(e.kept) + ", reads |-> " + names.function_of(e.reads);
        records.push_back(rec + "]");
    }
    std::FILE* f = std::fopen(path, "wb");
    if (!f) return 1;
    std::fprintf(f, "---- MODULE AppBusKeptTraceData ----\nEXTENDS Sequences, Integers\nTraceKeys == 1..%zu\nTraceVals == {", names.keys());
    for (std::size_t v = 1; v <= names.most(); ++v) std::fprintf(f, "%s\"v%zu\"", v == 1 ? "" : ", ", v);
    std::fprintf(f, "}\nTrace == <<\n");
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
