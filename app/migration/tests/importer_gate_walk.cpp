// Seeded trace walk binding the real gate (release_v1_gate) to app/migration/models/V1GateTrace.tla.
// Usage: importer_gate_walk SEED STEPS OUT.tla [--faulty-no-lock]
//
// The walk imports the made-up v1 (importer_v1_fixture.h make_v1_for_gate) and then takes seeded steps: v1 starts or
// stops (a stand-in that holds v1's store lock as v1.0.80's server does, an exclusive flock on <v1>/store), a v2
// engine opens or closes the v2 store (a stand-in holding the store as the engine does), the gate runs, or a fresh
// import replaces --to. The gate's observer records the code's state at each of its steps ("locked", "committed"); the
// walk records its own steps and the gate's end ("gate_done", or "gate_refused"). Every record carries, as read off
// the code and the disk: whether v1 wrote since the import in --to (moved), whether v1 runs, who holds v1's store lock (probed with a non-blocking flock of its own),
// the gate's phase, what the v2 store holds back and what it has live, and whether an engine has the store open.
//
//   held back   wake:<id> in import.v1_wake, owed:<session> in import.v1_pending, held:<id> in import.v1_mail
//   live        wake:<id> in bus.wake, owed:<session> a driver record with an open turn, a RETURNED owed or a queue, held:<id> one of
//               the held messages in bus.msg
//
// v1 starts only while nothing of its is live (the model's rule: after a release v1 is retired).
//
// --faulty-no-lock releases by hand while v1 runs, without the gate (and so without v1's lock): the trace then holds
// a release the model does not allow (TLC reports the step as a deadlock).
#include "../importer.h"
#include "../importer_gate.h"
#include "importer_v1_fixture.h"

#include "../../bus/types.h"
#include "../../drivers/sessions.h"
#include "../../store/fs.h"
#include "../../store/store.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include <cerrno>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/file.h>
#include <unistd.h>

namespace fs = std::filesystem;
using namespace nexus::app::migration;
namespace bus = nexus::app::bus;
namespace drivers = nexus::app::drivers;
namespace store = nexus::app::store;

namespace {

[[noreturn]] void die(const std::string& why) {
    std::fprintf(stderr, "importer_gate_walk: %s\n", why.c_str());
    std::exit(3);
}

struct Record {
    std::string op;
    std::string v1;
    std::string lock;
    std::string phase;
    std::set<std::string> gated;
    std::set<std::string> live;
    bool engine_open = false;
    bool moved = false;
    bool whole = false;
};

struct Held {
    std::set<std::string> gated, live;
};

class Walk final : public GateObserver {
public:
    Walk(std::string v1, std::string to) : v1_(std::move(v1)), to_(std::move(to)), os_(store::make_os_fs()) {}

    ~Walk() override { stop_v1(); }

    // ---- what the code and the disk hold ----

    Held read(const store::Store& st) const {
        Held h;
        for (const auto& rec : st.list(kV1GatedWakeKind)) h.gated.insert("wake:" + rec.key);
        for (const auto& rec : st.list("bus.wake")) h.live.insert("wake:" + rec.key);
        for (const auto& rec : st.list(kV1PendingKind)) h.gated.insert("owed:" + rec.key);
        for (const auto& rec : st.list(std::string(drivers::DriverSessionManager::kSessionKind))) {
            drivers::SessionSnapshot s;
            if (!drivers::decode_session_record(store::ByteSpan(rec.value), s).is_ok()) {
                die("a session record does not decode");
            }
            if (s.open_turn != 0 || s.return_owed != 0 || !s.queue.empty()) h.live.insert("owed:" + rec.key);
            if (s.return_owed != 0 && s.last_return_notice.find("notice ended-work-") != std::string::npos) {
                h.live.insert("ended:" + rec.key);
            }
        }
        for (const auto& rec : st.list(kV1GatedEndedWorkKind)) h.gated.insert("ended:" + rec.key);
        for (const auto& rec : st.list(kV1GatedMailKind)) h.gated.insert("held:" + rec.key);
        for (const auto& rec : st.list("bus.msg")) {
            bus::BusMessage m;
            if (!bus::decode_message(std::string(rec.value.begin(), rec.value.end()), m).ok) {
                die("a message does not decode");
            }
            if (items.count("held:" + m.id) != 0) h.live.insert("held:" + m.id);
        }
        return h;
    }

    Held read_now(const store::Store* given) const {
        if (given != nullptr) return read(*given);
        if (engine_) return read(*engine_);
        std::unique_ptr<store::Store> st;
        store::OpenOptions opts;
        opts.create_if_missing = false;
        opts.read_only = true;
        if (const auto s = store::Store::open(*os_, to_ + "/store", opts, st); !s.is_ok()) {
            die("the v2 store does not open to read: " + s.message());
        }
        return read(*st);
    }

    std::string lock_holder() const {
        if (v1_fd_ >= 0) return "v1";
        const int fd = ::open((v1_ + "/store").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) die("v1's store does not open to probe");
        const bool free = ::flock(fd, LOCK_EX | LOCK_NB) == 0;
        const int e = errno;
        ::close(fd);
        if (!free && e != EWOULDBLOCK) die("the probe of v1's lock failed");
        return free ? "free" : "gate";
    }

    void record(const std::string& op, const store::Store* given = nullptr) {
        Record r;
        r.op = op;
        r.v1 = v1_fd_ >= 0 ? "running" : "stopped";
        r.lock = lock_holder();
        r.phase = phase_;
        const Held h = read_now(given);
        r.gated = h.gated;
        r.live = h.live;
        r.engine_open = engine_ != nullptr;
        r.moved = v1_bytes() != imported_;
        r.whole = whole();
        records.push_back(std::move(r));
    }

    void on_step(std::string_view step, const store::Store* v2) override {
        if (step == "locked") {
            phase_ = "locked";
            record("gate_locked", v2);
        } else if (step == "committed") {
            phase_ = "committed";
            record("gate_committed", v2);
        } else {
            die("the gate told an unknown step");
        }
    }

    // ---- the steps ----

    void import(const std::string& op) {
        std::error_code ec;
        fs::remove_all(to_, ec);
        ImportOptions o;
        o.from = v1_;
        o.home_dir = v1_ + "-home";
        o.to = to_;
        ImportReport rep;
        if (const Status st = run_import(o, rep); !st.ok()) die("the import failed: " + st.message);
        imported_ = v1_bytes();
        if (items.empty()) {
            store::OpenOptions opts;
            opts.create_if_missing = false;
            opts.read_only = true;
            std::unique_ptr<store::Store> st;
            if (!store::Store::open(*os_, to_ + "/store", opts, st).is_ok()) die("the import's store does not open");
            items = read(*st).gated;
            if (items.empty()) die("the import held nothing back");
        }
        record(op);
    }

    // Before the first import (`tell` false) v1 is simply running; after it, v1 starts only while nothing of its is
    // live (retired once released).
    void start_v1(bool tell = true) {
        if (v1_fd_ >= 0) return;
        if (tell && !read_now(nullptr).live.empty()) return;
        v1_fd_ = ::open((v1_ + "/store").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (v1_fd_ < 0 || ::flock(v1_fd_, LOCK_EX | LOCK_NB) != 0) die("the stand-in v1 cannot take its lock");
        if (tell) record("v1_start");
    }

    void stop_v1(bool tell = false) {
        if (v1_fd_ < 0) return;
        ::close(v1_fd_);
        v1_fd_ = -1;
        if (tell) record("v1_stop");
    }

    // v1, running, goes on working: a message more in its log.
    void work_v1() {
        if (v1_fd_ < 0) return;
        nexus::app::migration::testing::v1_appends_message(v1_, ++log_seq_);
        record("v1_work");
    }

    void open_engine() {
        if (engine_) return;
        store::OpenOptions opts;
        opts.create_if_missing = false;
        if (const auto s = store::Store::open(*os_, to_ + "/store", opts, engine_); !s.is_ok()) {
            die("the stand-in engine cannot open the store: " + s.message());
        }
        record("engine_open");
    }

    void close_engine() {
        if (!engine_) return;
        if (!engine_->close().is_ok()) die("the stand-in engine's store does not close");
        engine_.reset();
        record("engine_close");
    }

    void gate() {
        GateOptions g;
        g.from = v1_;
        g.to = to_;
        g.observer = this;
        GateReport rep;
        const Status st = release_v1_gate(g, rep);
        phase_ = "idle";
        if (st.ok()) {
            record("gate_done");
        } else if (st.code == StatusCode::Refused) {
            record("gate_refused");
        } else {
            die("the gate failed: " + st.message);
        }
    }

    // The fault: while v1 runs, the gate's own move of the wakes, made by hand without v1's lock.
    void release_without_lock() {
        close_engine();
        if (v1_fd_ < 0) {
            v1_fd_ = ::open((v1_ + "/store").c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
            if (v1_fd_ < 0 || ::flock(v1_fd_, LOCK_EX | LOCK_NB) != 0) die("the stand-in v1 cannot take its lock");
            record("v1_start");
        }
        std::unique_ptr<store::Store> st;
        store::OpenOptions opts;
        opts.create_if_missing = false;
        if (!store::Store::open(*os_, to_ + "/store", opts, st).is_ok()) die("the faulty release's store");
        phase_ = "locked";
        record("gate_locked", st.get());
        const auto wakes = st->list(kV1GatedWakeKind);
        const auto done = st->transact([&](store::Transaction& tx) {
            for (const auto& rec : wakes) {
                if (auto s = tx.put("bus.wake", rec.key, rec.value); !s.is_ok()) return s;
                if (auto s = tx.erase(kV1GatedWakeKind, rec.key); !s.is_ok()) return s;
            }
            return store::Status::ok();
        });
        if (!done.is_ok()) die("the faulty release did not commit");
        phase_ = "committed";
        record("gate_committed", st.get());
        if (!st->close().is_ok()) die("the faulty release's store does not close");
        phase_ = "idle";
    }

    std::vector<Record> records;
    std::set<std::string> items;

private:
    // What the import now in --to says of itself, off its receipt, where the gate reads it.
    bool whole() const {
        std::ifstream in(to_ + "/" + kImportReceiptName, std::ios::binary);
        for (std::string line; std::getline(in, line);) {
            if (line == "stopped\t1") return true;
            if (line == "stopped\t0") return false;
        }
        die("the import's receipt does not say whether v1 was stopped");
    }

    // What the gate must find as it was imported, read off v1's directory.
    std::string v1_bytes() const {
        std::string all;
        for (const char* rel : {"/store/snapshot", "/store/log", "/notes/notes"}) {
            std::ifstream in(v1_ + rel, std::ios::binary);
            all += std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()) + "\n--\n";
        }
        return all;
    }

    std::string imported_;       // v1_bytes() when --to was imported
    std::uint64_t log_seq_ = 2;  // the last record of v1's log
    std::string v1_, to_;
    std::unique_ptr<store::Fs> os_;
    std::unique_ptr<store::Store> engine_;
    int v1_fd_ = -1;
    std::string phase_ = "idle";
};

std::string tla_bool(bool b) { return b ? "TRUE" : "FALSE"; }

std::string tla_set(const std::set<std::string>& s) {
    std::string out = "{";
    bool first = true;
    for (const auto& x : s) {
        out += std::string(first ? "" : ", ") + "\"" + x + "\"";
        first = false;
    }
    return out + "}";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s SEED STEPS OUT.tla [--faulty-no-lock]\n", argv[0]);
        return 2;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const std::size_t steps = static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10));
    const std::string out_path = argv[3];
    const bool faulty = argc > 4 && std::strcmp(argv[4], "--faulty-no-lock") == 0;
    if (argc > 4 && !faulty) {
        std::fprintf(stderr, "importer_gate_walk: unknown fault %s\n", argv[4]);
        return 2;
    }

    // tlc.cmake runs the walk in a directory of its own.
    const std::string base = fs::absolute("importer-gate-walk").string();
    std::error_code ec;
    fs::remove_all(base, ec);
    fs::create_directories(base);
    char resolved[PATH_MAX];
    const std::string root = ::realpath(base.c_str(), resolved) != nullptr ? std::string(resolved) : base;
    // With a notice of ended work v1 owes alder, so that each kind of thing the import holds back is one of the walk's.
    auto kept = nexus::app::migration::testing::fixture_store_for_gate();
    kept.sessions[1].driver.ended_work = {"sleep (pid 42): finished on its own before 2026-09-21T13:00:00Z"};
    nexus::app::migration::testing::make_v1_from(root + "/v1", kept);
    fs::create_directories(root + "/v1-home");

    nexus::app::store::Rng rng(seed);
    {
        Walk walk(root + "/v1", root + "/v2");
        if (rng.below(2) == 0) {
            // v1 running from the start: its lock is held before the import.
            walk.start_v1(false);
        }
        walk.import("init");
        bool forced = false;
        while (walk.records.size() < steps || (faulty && !forced)) {
            const std::uint64_t pick = rng.below(100);
            if (faulty && !forced && walk.records.size() > 3) {
                walk.release_without_lock();
                forced = true;
            } else if (pick < 8) {
                walk.work_v1();
            } else if (pick < 26) {
                if (rng.below(2) == 0) walk.start_v1();
                else walk.stop_v1(true);
            } else if (pick < 36) {
                walk.open_engine();
            } else if (pick < 50) {
                walk.close_engine();
            } else if (pick < 85) {
                walk.gate();
            } else {
                walk.close_engine();
                walk.import("import");
            }
        }

        std::ofstream out(out_path);
        out << "--------------------------- MODULE V1GateTraceData ---------------------------\n";
        out << "EXTENDS Sequences\n";
        // What the import held back, from the code: V1GateTrace.cfg binds the model's Items to these.
        out << "TraceItems == " << tla_set(walk.items) << "\n";
        out << "Trace == <<\n";
        for (std::size_t i = 0; i < walk.records.size(); ++i) {
            const auto& r = walk.records[i];
            out << "  [op |-> \"" << r.op << "\", v1 |-> \"" << r.v1 << "\", lock |-> \"" << r.lock
                << "\", phase |-> \"" << r.phase << "\", gated |-> " << tla_set(r.gated) << ", live |-> "
                << tla_set(r.live) << ", engineOpen |-> " << tla_bool(r.engine_open)
                << ", moved |-> " << tla_bool(r.moved) << ", whole |-> " << tla_bool(r.whole) << "]"
                << (i + 1 < walk.records.size() ? "," : "") << "\n";
        }
        out << ">>\n";
        out << "=============================================================================\n";
        out.close();
        std::printf("app_migration_importer_gate_walk: seed %llu wrote records %zu\n",
                    static_cast<unsigned long long>(seed), walk.records.size());
    }
    fs::remove_all(base, ec);
    return 0;
}
