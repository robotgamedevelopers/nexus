// The trace binding of a session's life (models/SessionLife.tla) to the code: a seeded walk drives the real Hub over a
// DurableStore on MemFs, as nexus-server does (each pass a batch, made durable by its flush), through creates at and
// past the limit on sessions, closes (of open sessions, and of closed or unknown ones, which are refused), flushes,
// and crashes that keep nothing the batch had not made durable, each followed by a restart that opens the store again.
// After each step it records the event and what the store holds: the next id, the open sessions, the closed ones, and
// the count the limit is checked against. It writes SessionLifeTraceData.tla, which models/SessionLifeTrace.tla checks
// step by step against the spec (tests/store/CMakeLists.txt, tlc_store_session_life_trace_*).
//
//   session_close_walk <seed> <steps> [--fault count|volatile|dirty] <out.tla>
//
// It also does work in sessions (a prompt sent), sends Command-N's opening prompt (Action::opening, which the hub keeps
// no entry of; the AI's answer to it is written, and the session stays clean: Glenn, 2026-12-05, "when I cmd-w on a
// session, "Let's begin" is marking it dirty, and it shouldn't :)"), and Command-W's no-question archive: the archive is sent only when
// sync::archivesWithoutAsking says so of the session as the hub states it (the window's rule); otherwise the window would
// ask, and the walk records that it asked and sends nothing. It records the open sessions held clean.
//
// --fault runs the code with DurableStore::TestFault set, which TLC must reject: `count` counts closed sessions toward
// the limit; `volatile` writes a close to the store as the session still open; `dirty` keeps a session clean whatever
// goes into it, so a dirty session is archived unasked. No time, no sockets, no network, no
// files but the one written.

#include "server/durable.h"
#include "store/fs.h"
#include "sync/actions.h"
#include "sync/client.h"
#include "sync/hub.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace {

using namespace nexus;
using namespace nexus::sync;

constexpr std::size_t kLimit = 3;   // SessionLifeTrace.cfg's Limit

struct Record {
    std::string event;
    SessionId id = 0;
    SessionId next = 0;
    std::vector<SessionId> open, closed;
    std::size_t count = 0;
    std::vector<SessionId> clean;
};

std::string set(const std::vector<SessionId>& ids) {
    std::string out = "{";
    for (std::size_t i = 0; i < ids.size(); ++i) out += (i ? ", " : "") + std::to_string(ids[i]);
    return out + "}";
}

class Walk {
public:
    explicit Walk(server::DurableStore::TestFault fault) : fault_(fault) { open(); }

    bool open() {
        hub_.reset();
        ds_ = std::make_unique<server::DurableStore>();
        std::string why;
        if (!ds_->open(fs_, "store", &why)) {
            std::fprintf(stderr, "session_close_walk: open: %s\n", why.c_str());
            return false;
        }
        ds_->testFault(fault_);
        Limits limits;
        limits.sessions = kLimit;
        hub_ = std::make_unique<Hub>(*ds_, limits);
        ds_->beginBatch();
        return true;
    }

    void record(const std::string& event, SessionId id) {
        std::vector<SessionId> clean;
        for (const SessionId open : ds_->ids())
            if (ds_->find(open)->info.clean) clean.push_back(open);
        trace.push_back({event, id, ds_->nextId(), ds_->ids(), ds_->closedIds(), ds_->size(), clean});
    }

    void work(SessionId id) {
        Action a;
        a.num = ds_->applied("w") + 1;
        a.kind = ActionKind::Send;
        a.session = id;
        a.text = "work";
        std::string why;
        hub_->apply(a, &why, "w");      // refused for a session closed or not held, counted
        record("work", id);
    }

    void opening(SessionId id) {
        Action a;
        a.num = ds_->applied("w") + 1;
        a.kind = ActionKind::Send;
        a.session = id;
        a.text = "Let's begin";
        a.opening = true;
        std::string why;
        hub_->apply(a, &why, "w");      // the AI's answer is written (no responder: the hub's placeholder); refused for a
        record("opening", id);          // session closed or not held, counted
    }

    void commandW(SessionId id) {
        const SessionView* view = hub_->state().find(id);
        if (view == nullptr || !archivesWithoutAsking(*view)) {
            record("asked", id);        // the window asks; nothing is sent until a yes
            return;
        }
        Action a;
        a.num = ds_->applied("w") + 1;
        a.kind = ActionKind::Close;
        a.session = id;
        a.text = std::string(kArchiveClose);
        std::string why;
        hub_->apply(a, &why, "w");
        record("unasked", id);
    }

    void make(std::uint64_t ai) {
        Action a;
        a.num = ds_->applied("w") + 1;
        a.kind = ActionKind::Create;
        a.aiName = "ai" + std::to_string(ai);
        std::string why;
        hub_->apply(a, &why, "w");      // refused at the limit, counted
        record("make", 0);
    }

    void close(SessionId id) {
        Action a;
        a.num = ds_->applied("w") + 1;
        a.kind = ActionKind::Close;
        a.session = id;
        std::string why;
        hub_->apply(a, &why, "w");      // refused for a session closed or not held, counted
        record("close", id);
    }

    bool flush() {
        std::string why;
        if (!ds_->flush(&why)) {
            std::fprintf(stderr, "session_close_walk: flush: %s\n", why.c_str());
            return false;
        }
        ds_->beginBatch();
        record("flush", 0);
        return true;
    }

    bool crash() {
        hub_.reset();
        ds_.reset();
        fs_.crash(fs_.plan_all(false));     // nothing the batch had not made durable survives
        if (!open()) return false;
        record("crash", 0);
        return true;
    }

    std::vector<SessionId> openIds() const { return ds_->ids(); }
    SessionId nextId() const { return ds_->nextId(); }

    std::vector<Record> trace;

private:
    server::DurableStore::TestFault fault_;
    store::MemFs fs_;
    std::unique_ptr<server::DurableStore> ds_;
    std::unique_ptr<Hub> hub_;
};

int usage() {
    std::fprintf(stderr, "usage: session_close_walk <seed> <steps> [--fault count|volatile|dirty] <out.tla>\n");
    return 2;
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 4 && argc != 6) return usage();
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const int steps = std::atoi(argv[2]);
    auto fault = server::DurableStore::TestFault::None;
    if (argc == 6) {
        if (std::strcmp(argv[3], "--fault") != 0) return usage();
        if (std::strcmp(argv[4], "count") == 0) fault = server::DurableStore::TestFault::CountClosed;
        else if (std::strcmp(argv[4], "volatile") == 0) fault = server::DurableStore::TestFault::VolatileClose;
        else if (std::strcmp(argv[4], "dirty") == 0) fault = server::DurableStore::TestFault::NeverDirty;
        else return usage();
    }
    const char* out = argv[argc - 1];
    store::Rng rng(seed);
    Walk walk(fault);
    walk.record("init", 0);
    for (int i = 0; i < steps; ++i) {
        const std::uint64_t pick = rng.below(29);
        // Mostly an open session; now and then one closed already or never made (refused, counted).
        const auto target = [&] {
            const auto open = walk.openIds();
            return !open.empty() && rng.below(5) != 0 ? open[rng.below(open.size())] : 1 + rng.below(walk.nextId() + 1);
        };
        if (pick < 7) {
            walk.make(rng.below(4));
        } else if (pick < 11) {
            walk.close(target());
        } else if (pick < 15) {
            walk.work(target());
        } else if (pick < 19) {
            walk.commandW(target());
        } else if (pick < 22) {
            walk.opening(target());
        } else if (pick < 27) {
            if (!walk.flush()) return 1;
        } else {
            if (!walk.crash()) return 1;
        }
    }
    std::ofstream f(out);
    f << "---- MODULE SessionLifeTraceData ----\n"
         "\\* Written by tests/store/session_close_walk.cpp (seed " << seed << ", " << steps << " steps).\n"
         "EXTENDS Sequences\nTrace == <<\n";
    for (std::size_t i = 0; i < walk.trace.size(); ++i) {
        const Record& r = walk.trace[i];
        f << "  [event |-> \"" << r.event << "\", id |-> " << r.id << ", next |-> " << r.next << ", open |-> "
          << set(r.open) << ", closed |-> " << set(r.closed) << ", count |-> " << r.count << ", clean |-> "
          << set(r.clean) << "]"
          << (i + 1 < walk.trace.size() ? ",\n" : "\n");
    }
    f << ">>\n====\n";
    if (!f) {
        std::fprintf(stderr, "session_close_walk: could not write %s\n", out);
        return 1;
    }
    std::printf("session_close_walk: %zu records to %s\n", walk.trace.size(), out);
    return 0;
}
