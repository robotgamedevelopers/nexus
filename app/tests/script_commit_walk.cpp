// Seeded trace walk binding app/engine/models/ScriptCommit.tla to app/engine/script_commit.cpp: the real ScriptTx and
// settle_script_outbox (the loop the engine runs) over a real store on in-memory files, closed and opened again at every crash, and the real bus. The script is
// two steps, as a sprint tick's: "deal" marks a card and owes its message, "done" marks a stream and owes its. After
// every step the walk records what the store, the bus and the call hold, which ScriptCommitTrace.tla checks.
//
// Faults (--faulty-KIND): no-id sends without an upstream id (Matches must refuse it); disabled-step records a commit
// while no call runs (the trace must deadlock).
#include "app/bus/bus.h"
#include "app/engine/script_commit.h"
#include "app/store/fs.h"
#include "walk.h"

#include <array>
#include <cstdio>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace bus = nexus::app::bus;
namespace engine = nexus::app::engine;
namespace store = nexus::app::store;

namespace {

const std::array<std::string, 2> kSteps{{"deal", "done"}};

std::string set_of(const std::set<std::string>& names) {
    std::string out = "{";
    for (const std::string& n : names) out += (out.size() > 1 ? ", \"" : "\"") + n + "\"";
    return out + "}";
}

struct World {
    store::MemFs fs;
    std::unique_ptr<store::Store> store;
    bus::MemoryStoreBackend bus_store;
    bus::ManualClock clock{1000};
    bus::BuiltinSecretScanner scanner;
    bus::NullWakeSink sink;
    std::unique_ptr<bus::BusEngine> bus;

    std::optional<engine::ScriptTx> tx;   // the running call
    int pc = 0;
    bool gone = false;
    std::set<std::string> draining;   // what this process has taken up and not carried out
    std::set<std::string> refused;

    bool open() {
        store.reset();
        bus.reset();
        store::OpenOptions opts;
        if (!store::Store::open(fs, "store", opts, store).is_ok()) return false;
        bus = std::make_unique<bus::BusEngine>(bus_store, clock, scanner, sink);
        return true;
    }
    bool make() {
        std::uint64_t sid = 0;
        return open() && bus->init_home("0193a6f2-4c1e-7d3b-9a52-61f0c8e2b7a4").ok && bus->add_ai("nova").ok &&
               bus->add_ai("orla").ok && bus->open_session("nova", sid).ok && bus->open_session("orla", sid).ok;
    }
    bool take_up() {
        std::optional<engine::ScriptOutboxBatch> batch;
        if (!engine::oldest_script_batch(*store, batch).is_ok()) return false;
        draining.clear();
        if (batch) {
            for (const auto& e : batch->effects) draining.insert(e.subject);
        }
        return true;
    }
    bool outbox() const { return !store->list(engine::ScriptTx::kOutboxKind).empty(); }
    std::set<std::string> marked() const {
        std::set<std::string> out;
        for (const std::string& s : kSteps) {
            if (store->get("sprint", s)) out.insert(s);
        }
        return out;
    }
};

}  // namespace

int main(int argc, char** argv) {
    walk::Args args;
    if (!walk::parse(argc, argv, args)) return 2;
    if (!args.faulty.empty() && args.faulty != "no-id" && args.faulty != "disabled-step") {
        std::fprintf(stderr, "script_commit_walk: unknown fault '%s'\n", args.faulty.c_str());
        return 1;
    }
    auto w = std::make_unique<World>();
    if (!w->make()) return 1;

    std::vector<std::string> records;
    bool ok = true;
    const auto emit = [&](const char* op, const std::string& s) {
        std::optional<engine::ScriptOutboxBatch> stored;
        ok = ok && engine::oldest_script_batch(*w->store, stored).is_ok();
        std::set<std::string> outbox, seen, staged;
        if (stored) {
            for (const auto& e : stored->effects) outbox.insert(e.subject);
        }
        if (w->tx) {
            for (const auto& e : w->tx->effects()) staged.insert(e.subject);
        }
        const bus::BusState st = w->bus->snapshot();
        std::array<int, 2> sent{};
        for (const auto& m : st.messages) {
            for (std::size_t i = 0; i < kSteps.size(); ++i) {
                if (m.subject != kSteps[i]) continue;
                ++sent[i];
                if (!m.upstream_id.empty() && st.seen_upstream_ids.count(m.upstream_id)) seen.insert(kSteps[i]);
            }
        }
        records.push_back(std::string("[op |-> \"") + op + "\", s |-> \"" + s + "\", marked |-> " + set_of(w->marked()) +
                          ", outbox |-> " + set_of(outbox) + ", seen |-> " + set_of(seen) + ", sent |-> [deal |-> " +
                          std::to_string(sent[0]) + ", done |-> " + std::to_string(sent[1]) + "], pc |-> " +
                          std::to_string(w->pc) + ", staged |-> " + set_of(staged) + ", draining |-> " +
                          set_of(w->draining) + ", refused |-> " + set_of(w->refused) + "]");
    };

    walk::Random rnd(args.seed);
    bool fault_reached = false;
    const auto crash = [&] {
        w->tx.reset();
        w->pc = 0;
        w->store.reset();
        w->fs.clean_reboot();
        ok = w->open() && w->take_up();
        emit("crash", "");
    };
    // The engine's own loop, ended by a crash now and then after any of its steps.
    bool had_ids = false;
    const auto settle = [&] {
        using Outcome = engine::ScriptOutboxHands::Outcome;
        engine::ScriptOutboxHands hands;
        hands.carry_out = [&](const engine::ScriptEffect& e, const std::string& id, std::string& why) {
            bus::SendRequest req;
            req.from_ai = e.seat;
            req.to = e.to;
            req.subject = e.subject;
            req.body = e.body;
            if (args.faulty == "no-id") fault_reached = true;
            else req.upstream_id = id;
            const auto rc = w->bus->send(req);
            why = rc.status.code;
            return rc.status.ok || rc.status.code == "duplicate_upstream" ? Outcome::Done : Outcome::Refused;
        };
        hands.refused = [&](const engine::ScriptEffect& e, const std::string&) { w->refused.insert(e.subject); };
        hands.forget_ids = [&] { ok = ok && w->bus->forget_upstream_ids(engine::kScriptUpstreamPrefix).ok; };
        hands.stopped = [&](const char* step, const engine::ScriptEffect* e) {
            const std::string at = step;
            if (at == "sent") {
                w->draining.erase(e->subject);
                emit("send", e->subject);
            } else if (at == "erased") {
                emit("erase", "");
            } else if (at == "forgot" && had_ids) {
                emit("forget", "");
            }
            had_ids = !w->bus->snapshot().seen_upstream_ids.empty();
            return rnd.below(5) == 0;
        };
        if (!engine::settle_script_outbox(*w->store, hands)) crash();
    };
    emit("init", "");
    int settled = 0;
    while (ok && static_cast<int>(records.size()) < args.steps + 1) {
        const unsigned pick = rnd.below(10);
        if (args.faulty == "disabled-step" && !fault_reached && w->pc == 0 && records.size() > 5) {
            fault_reached = true;
            emit("commit", "");
        } else if (settled > 3) {
            // Every step met its end: a new world meets them again.
            w = std::make_unique<World>();
            ok = w->make();
            settled = 0;
            emit("fresh", "");
        } else if (pick == 0) {
            crash();
        } else if (w->pc != 0 && pick == 1) {
            w->tx.reset();
            w->pc = 0;
            emit("cut", "");
        } else if (w->pc == 3) {
            ok = w->tx->commit().is_ok();
            w->tx.reset();
            w->pc = 0;
            ok = ok && w->take_up();
            emit("commit", "");
        } else if (w->pc != 0) {
            const std::string& s = kSteps[static_cast<std::size_t>(w->pc - 1)];
            if (!w->tx->get(s)) {
                ok = w->tx->write({{s, std::string("{}")}}).is_ok() && w->tx->get(s)->version == w->store->seq() + 1;
                w->tx->add({engine::ScriptEffect::Op::BusSend, "nova", "orla", s, "body of " + s, ""});
            }
            ++w->pc;
            emit("step", s);
        } else if (!w->draining.empty() || w->outbox()) {
            settle();
        } else if (pick == 2 && rnd.below(4) == 0 && !w->gone) {
            w->gone = w->bus->remove_ai("orla").ok;
            ok = w->gone;
            emit("leave", "");
        } else {
            if (w->marked().size() == kSteps.size()) ++settled;
            w->tx.emplace(*w->store);
            w->pc = 1;
            emit("start", "");
        }
    }
    if (!ok) {
        std::fprintf(stderr, "script_commit_walk: a step the walk needs was refused\n");
        return 1;
    }
    if (!args.faulty.empty() && !fault_reached) {
        std::fprintf(stderr, "script_commit_walk: fault '%s' was never reached\n", args.faulty.c_str());
        return 1;
    }
    return walk::write(args.out, "ScriptCommitTraceData", records, "") ? 0 : 1;
}
