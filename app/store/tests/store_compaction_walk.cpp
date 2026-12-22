// Seeded trace walk of the real Store, Journal and Compaction over MemFs, for TLC to check against
// app/store/models/AppStoreCompactionTrace.tla (the off-thread compaction of app/store/compaction.cpp).
//
//   app_store_compaction_walk SEED STEPS OUT.tla [--faulty-droptail]
//
// The walk is the owner thread and the worker both: a compaction's build runs between two of the owner's steps, which
// the model allows since the build reads only bytes that do not change while it is out. Crashes come between steps,
// and inside a publish right after each of its directory syncs. After each observed step the record carries the
// code's own state: the store's seq and compaction phase, and the snapshot, log and floor read back from the files.
// --faulty-droptail publishes an empty log (Journal::Fault::DropCompactionTail): TLC must refuse that trace.

#include "store.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::store;

const char* kDir = "w";
constexpr std::uint64_t kMaxTx = 400;  // AppStoreCompactionTrace.cfg MaxTx
constexpr int kMaxCrash = 120;         // AppStoreCompactionTrace.cfg MaxCrash

// MemFs that can die right after the n-th directory sync from now: the sync is durable, the call reports failure,
// and every later call fails until the walk lets the dead store go.
class WalkFs : public Fs {
public:
    explicit WalkFs(MemFs& inner) : inner_(inner) {}

    void crash_after_syncs(int n) { crash_after_ = n; syncs_ = 0; }
    int syncs() const { return syncs_; }
    bool crashed() const { return crashed_; }
    void revive() { crashed_ = false; crash_after_ = 0; }

    Status make_dir(const std::string& d) override { return dead() ? gone() : inner_.make_dir(d); }
    Status list(const std::string& d, std::vector<std::string>& n) override { return dead() ? gone() : inner_.list(d, n); }
    Status read_whole(const std::string& p, Bytes& o) override { return dead() ? gone() : inner_.read_whole(p, o); }
    Status write_new(const std::string& p, ByteSpan d) override { return dead() ? gone() : inner_.write_new(p, d); }
    Status sync_with_new_file(AppendFile& a, const std::string& p, ByteSpan d) override {
        return dead() ? gone() : inner_.sync_with_new_file(a, p, d);
    }
    Status rename(const std::string& f, const std::string& t) override { return dead() ? gone() : inner_.rename(f, t); }
    Status remove(const std::string& p) override { return dead() ? gone() : inner_.remove(p); }
    Status sync_dir(const std::string& d) override {
        if (dead()) return gone();
        Status s = inner_.sync_dir(d);
        if (!s.is_ok()) return s;
        ++syncs_;
        if (crash_after_ > 0 && syncs_ == crash_after_) {
            crash_after_ = 0;
            crashed_ = true;
            inner_.crash(MemFs::CrashPlan{});
            return Status::failed("walk: the process died after this directory sync");
        }
        return s;
    }
    Status open_append(const std::string& p, std::unique_ptr<AppendFile>& o, std::uint64_t* sz) override {
        return dead() ? gone() : inner_.open_append(p, o, sz);
    }
    Status truncate_and_sync(const std::string& p, std::uint64_t b) override {
        return dead() ? gone() : inner_.truncate_and_sync(p, b);
    }
    Status lock(const std::string& d, LockMode m, std::unique_ptr<FileLock>& o) override {
        return dead() ? gone() : inner_.lock(d, m, o);
    }
    Status adopt_lock(const std::string& d, int fd, std::unique_ptr<FileLock>& o) override {
        return dead() ? gone() : inner_.adopt_lock(d, fd, o);
    }

private:
    bool dead() const { return crashed_; }
    static Status gone() { return Status::failed("walk: the process is dead"); }

    MemFs& inner_;
    int crash_after_ = 0;
    int syncs_ = 0;
    bool crashed_ = false;
};

std::string tla_seq(const std::vector<std::uint64_t>& v) {
    std::string out = "<<";
    for (std::size_t i = 0; i < v.size(); ++i) out += (i ? ", " : "") + std::to_string(v[i]);
    return out + ">>";
}

struct Observed {
    bool up = false;
    std::uint64_t mem = 0;
    std::uint64_t snap = 0;
    std::vector<std::uint64_t> log;
    std::uint64_t floor = 0;
    std::string phase = "none";
};

// Reads the files as they are now (MemFs, below the walk's wrapper) and the store's own state.
Observed observe(MemFs& mem, const Store* store) {
    Observed o;
    o.up = store != nullptr;
    if (store != nullptr) {
        o.mem = store->seq();
        const auto job = store->current_compaction();
        if (job != nullptr) o.phase = compaction_phase_name(job->phase());
    }
    const std::string dir = kDir;
    Bytes b;
    if (mem.read_whole(dir + "/snapshot", b).is_ok() && b.size() >= Journal::kSnapshotHeaderBytes) {
        o.snap = get_u64(b.data() + 8);
    }
    if (mem.read_whole(dir + "/log", b).is_ok()) {
        std::size_t pos = 0;
        while (b.size() - pos >= Journal::kBatchHeaderBytes) {
            o.log.push_back(get_u64(b.data() + pos + 8));
            pos += Journal::kBatchHeaderBytes + get_u32(b.data() + pos + 20);
        }
    }
    if (mem.read_whole(dir + "/log.floor", b).is_ok() && b.size() >= 12) {
        o.floor = get_u64(b.data() + 4);
    }
    return o;
}

struct TraceWriter {
    std::vector<std::string> records;

    void push(const std::string& op, bool observed, const Observed& o, std::uint64_t acked, std::uint64_t job = 0,
              bool ok = true) {
        std::ostringstream os;
        os << "[op |-> \"" << op << "\", observed |-> " << (observed ? "TRUE" : "FALSE")
           << ", up |-> " << (o.up ? "TRUE" : "FALSE") << ", mem |-> " << o.mem << ", acked |-> " << acked
           << ", snap |-> " << o.snap << ", log |-> " << tla_seq(o.log) << ", floor |-> " << o.floor
           << ", phase |-> \"" << o.phase << "\", job |-> " << job << ", ok |-> " << (ok ? "TRUE" : "FALSE") << "]";
        records.push_back(os.str());
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s SEED STEPS OUT.tla [--faulty-droptail]\n", argv[0]);
        return 1;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const int steps = std::atoi(argv[2]);
    const std::string out_path = argv[3];
    const bool faulty_droptail = argc > 4 && std::strcmp(argv[4], "--faulty-droptail") == 0;

    Rng rng(seed == 0 ? 1 : seed);
    MemFs mem;
    WalkFs wfs(mem);
    TraceWriter tw;
    std::unique_ptr<Store> store;
    std::map<std::uint64_t, std::shared_ptr<Compaction>> jobs;  // the jobs of the store now open, by model id
    std::uint64_t next_job = 1;
    std::uint64_t acked = 0;
    int crashes = 0;

    OpenOptions opts;
    opts.auto_compact_bytes = 0;
    opts.max_history_entries = 7;
    if (faulty_droptail) opts.journal_fault = Journal::Fault::DropCompactionTail;

    const auto record = [&](const std::string& op, bool observed, std::uint64_t job = 0, bool ok = true) {
        tw.push(op, observed, observe(mem, store.get()), acked, job, ok);
    };
    const auto die = [&]() {
        if (store != nullptr) {
            store->abandon_lock_for_test();
            store.reset();
        }
        jobs.clear();
        wfs.revive();
        ++crashes;
        record("crash", true);
    };
    const auto current_id = [&]() -> std::uint64_t {
        const auto cur = store->current_compaction();
        for (const auto& [id, job] : jobs) {
            if (job == cur) return id;
        }
        return 0;
    };

    // The model's Init is the first record: no step leads to it.
    tw.push("init", true, Observed{}, 0);
    int guard = 0;
    while (static_cast<int>(tw.records.size()) - 1 < steps && ++guard < steps * 20) {
        if (store == nullptr) {
            const Status os = Store::open(wfs, kDir, opts, store);
            if (!os.is_ok()) {
                std::fprintf(stderr, "walk: open refused: %s\n", os.message().c_str());
                store.reset();
                record("open", true);
                break;  // the model has no step for a refused open: TLC fails the trace here
            }
            record("open", true);
            continue;
        }

        const std::uint64_t choice = rng.below(100);
        const std::uint64_t cur_id = current_id();
        const auto cur = cur_id != 0 ? jobs[cur_id] : nullptr;

        if (choice < 38) {
            if (store->seq() >= kMaxTx) continue;
            const std::uint64_t i = store->seq() + 1;
            const Status cs = store->transact([&](Transaction& tx) {
                const std::string key = "k" + std::to_string(i % 5);
                if (i % 9 == 0) return tx.erase("t", key);
                return tx.put("t", key, Bytes(static_cast<std::size_t>(1 + i % 13), static_cast<std::uint8_t>(i)));
            });
            if (!cs.is_ok()) {
                std::fprintf(stderr, "walk: commit refused: %s\n", cs.message().c_str());
                return 1;
            }
            acked = store->seq();
            record("commit", true);
        } else if (choice < 50) {
            if (next_job >= 120) continue;  // AppStoreCompactionTrace.cfg MaxJobs
            std::shared_ptr<Compaction> job;
            if (!store->begin_compaction(job).is_ok()) continue;
            jobs[next_job] = job;
            record("begin", true, next_job);
            ++next_job;
        } else if (choice < 64) {
            if (cur == nullptr || cur->phase() != Compaction::Phase::Queued || cur->abandoned()) continue;
            const bool fail_write = rng.below(6) == 0;
            record("build_start", false, cur_id);
            if (fail_write) mem.fail_next_write(1);
            const bool ok = cur->run().is_ok();
            mem.clear_faults();
            record("build_end", true, cur_id, ok);
        } else if (choice < 80) {
            if (cur == nullptr) continue;
            const Compaction::Phase phase = cur->phase();
            if (phase == Compaction::Phase::Failed || phase == Compaction::Phase::Stopped) {
                (void)store->finish_compaction(cur);
                record("finish_unbuilt", true);
                continue;
            }
            if (phase != Compaction::Phase::Built) continue;
            // Die right after the publish's 1st, 2nd, 3rd or 4th directory sync, or not at all.
            const int crash_at = crashes < kMaxCrash - 2 && rng.below(3) == 0 ? 1 + static_cast<int>(rng.below(4)) : 0;
            wfs.crash_after_syncs(crash_at);
            const Status fs = store->finish_compaction(cur);
            const int synced = wfs.syncs();
            const bool crashed = wfs.crashed();
            wfs.crash_after_syncs(0);
            if (!crashed && !fs.is_ok()) {
                std::fprintf(stderr, "walk: publish failed: %s\n", fs.message().c_str());
                return 1;
            }
            const char* steps_in_order[] = {"pub_snapshot", "pub_lognew", "pub_swap", "pub_floor"};
            const int done = crashed ? synced : 4;
            for (int k = 0; k < done; ++k) {
                record(steps_in_order[k], !crashed && k == 3);
            }
            if (crashed) die();
        } else if (choice < 88) {
            std::vector<std::uint64_t> open_ids;
            for (const auto& [id, job] : jobs) {
                const auto p = job->phase();
                if (!job->abandoned() && p != Compaction::Phase::Stopped) open_ids.push_back(id);
            }
            if (open_ids.empty()) continue;
            const std::uint64_t id = open_ids[rng.below(open_ids.size())];
            store->abandon_compaction(jobs[id]);
            record("abandon", true, id);
        } else if (choice < 96) {
            if (crashes >= kMaxCrash - 1) continue;
            store->abandon_lock_for_test();
            store.reset();
            mem.clean_reboot();
            jobs.clear();
            ++crashes;
            record("crash", true);
        } else {
            if (crashes >= kMaxCrash - 1) continue;
            (void)store->close();
            store.reset();
            jobs.clear();
            ++crashes;
            record("crash", true);
        }
    }

    std::FILE* f = std::fopen(out_path.c_str(), "wb");
    if (f == nullptr) {
        std::fprintf(stderr, "cannot write %s\n", out_path.c_str());
        return 1;
    }
    std::fprintf(f, "---- MODULE AppStoreCompactionTraceData ----\nEXTENDS Sequences, Integers\n\nTrace == <<\n");
    for (std::size_t i = 0; i < tw.records.size(); ++i) {
        std::fprintf(f, "  %s%s\n", tw.records[i].c_str(), (i + 1 < tw.records.size()) ? "," : "");
    }
    std::fprintf(f, ">>\n====\n");
    if (std::fclose(f) != 0) return 1;
    std::printf("records %zu\n", tw.records.empty() ? 0 : tw.records.size() - 1);
    return 0;
}
