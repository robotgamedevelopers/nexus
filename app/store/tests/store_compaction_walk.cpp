// Seeded trace walk of the real Store, Journal and Compaction over MemFs, for TLC to check against
// app/store/models/AppStoreCompactionTrace.tla (the off-thread compaction of app/store/compaction.cpp).
//
//   app_store_compaction_walk SEED STEPS OUT.tla [--faulty-droptail]
//
// The walk is the owner thread and the worker both. The worker's build runs for real, and at its file operations
// (after it writes snapshot.tmp, after it renames the snapshot, after it syncs) the walk, as the owner, commits: the
// build reads only bytes that do not change while it is out, so that is what the threads do. Faults are injected the
// same way: a failed snapshot.tmp write, a failed directory sync in the build or in any publish step, and crashes
// right after a directory operation whose sync has not run (each pending operation kept or dropped at random), and
// between steps. After each observed step the record carries the code's own state: the store's seq, failure and
// compaction phase, and the snapshot, log and floor read back from the files. A store left failed fail-stops: the
// walk crashes it, as the engine does.
// --faulty-droptail publishes an empty log (Journal::Fault::DropCompactionTail): TLC must refuse that trace.

#include "store.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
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
constexpr std::uint64_t kMaxJobs = 120;

// MemFs with hooks after each operation (never inside one), an injectable directory-sync failure, and death: once the
// walk crashes the files under a running call, every later call of that call fails until the walk lets the store go.
class WalkFs : public Fs {
public:
    using Hook = std::function<void(const char* op, const std::string& name, bool ok)>;

    explicit WalkFs(MemFs& inner) : inner_(inner) {}

    Hook hook;
    int fail_syncdir_in = 0;  // the n-th directory sync from now fails, undone
    bool dead = false;

    Status make_dir(const std::string& d) override { return dead ? gone() : inner_.make_dir(d); }
    Status list(const std::string& d, std::vector<std::string>& n) override { return dead ? gone() : inner_.list(d, n); }
    Status read_whole(const std::string& p, Bytes& o) override { return dead ? gone() : inner_.read_whole(p, o); }
    Status read_range(const std::string& p, std::uint64_t off, std::uint64_t len, Bytes& o) override {
        return dead ? gone() : inner_.read_range(p, off, len, o);
    }
    Status write_new(const std::string& p, ByteSpan d) override {
        if (dead) return gone();
        Status s = inner_.write_new(p, d);
        after("write", p, s.is_ok());
        return s;
    }
    Status sync_with_new_file(AppendFile& a, const std::string& p, ByteSpan d) override {
        return dead ? gone() : inner_.sync_with_new_file(a, p, d);
    }
    Status rename(const std::string& f, const std::string& t) override {
        if (dead) return gone();
        Status s = inner_.rename(f, t);
        after("rename", t, s.is_ok());
        return dead ? gone() : s;
    }
    Status remove(const std::string& p) override {
        if (dead) return gone();
        Status s = inner_.remove(p);
        after("remove", p, s.is_ok());
        return dead ? gone() : s;
    }
    Status sync_dir(const std::string& d) override {
        if (dead) return gone();
        Status s = Status::ok();
        if (fail_syncdir_in > 0 && --fail_syncdir_in == 0) {
            s = Status::failed("walk: injected directory sync failure");
        } else {
            s = inner_.sync_dir(d);
        }
        after("syncdir", d, s.is_ok());
        return dead ? gone() : s;
    }
    Status open_append(const std::string& p, std::unique_ptr<AppendFile>& o, std::uint64_t* sz) override {
        return dead ? gone() : inner_.open_append(p, o, sz);
    }
    Status truncate_and_sync(const std::string& p, std::uint64_t b) override {
        return dead ? gone() : inner_.truncate_and_sync(p, b);
    }
    Status lock(const std::string& d, LockMode m, std::unique_ptr<FileLock>& o) override {
        return dead ? gone() : inner_.lock(d, m, o);
    }
    Status adopt_lock(const std::string& d, int fd, std::unique_ptr<FileLock>& o) override {
        return dead ? gone() : inner_.adopt_lock(d, fd, o);
    }

private:
    void after(const char* op, const std::string& path, bool ok) {
        if (!hook || in_hook_ || dead) return;
        in_hook_ = true;  // the owner's commits inside the hook are not the call being watched
        hook(op, name_of(path), ok);
        in_hook_ = false;
    }
    static Status gone() { return Status::failed("walk: the process is dead"); }

    MemFs& inner_;
    bool in_hook_ = false;
};

std::string tla_seq(const std::vector<std::uint64_t>& v) {
    std::string out = "<<";
    for (std::size_t i = 0; i < v.size(); ++i) out += (i != 0 ? ", " : "") + std::to_string(v[i]);
    return out + ">>";
}

struct WalkRecord {
    std::string op;
    bool observed = false;
    bool up = false;
    bool failed = false;
    std::uint64_t mem = 0;
    std::uint64_t acked = 0;
    std::uint64_t snap = 0;
    std::vector<std::uint64_t> log;
    std::uint64_t floor = 0;
    std::string phase = "none";
    std::uint64_t job = 0;
    bool ok = true;
};

// Reads the files as they are now (MemFs, below the walk's wrapper) and the store's own state into r.
void observe(MemFs& mem, const Store* store, WalkRecord& r) {
    r.up = store != nullptr;
    r.failed = false;
    r.mem = 0;
    r.phase = "none";
    if (store != nullptr) {
        r.mem = store->seq();
        r.failed = store->failed();
        const auto job = store->current_compaction();
        if (job != nullptr) r.phase = compaction_phase_name(job->phase());
    }
    const std::string dir = kDir;
    Bytes b;
    r.snap = 0;
    if (mem.read_whole(dir + "/snapshot", b).is_ok() && b.size() >= Journal::kSnapshotHeaderBytes) {
        r.snap = get_u64(b.data() + 8);
    }
    r.log.clear();
    if (mem.read_whole(dir + "/log", b).is_ok()) {
        std::size_t pos = 0;
        while (b.size() - pos >= Journal::kBatchHeaderBytes) {
            r.log.push_back(get_u64(b.data() + pos + 8));
            pos += Journal::kBatchHeaderBytes + get_u32(b.data() + pos + 20);
        }
    }
    r.floor = 0;
    if (mem.read_whole(dir + "/log.floor", b).is_ok() && b.size() >= 12) {
        r.floor = get_u64(b.data() + 4);
    }
}

std::string format(const WalkRecord& r) {
    std::ostringstream os;
    os << "[op |-> \"" << r.op << "\", observed |-> " << (r.observed ? "TRUE" : "FALSE")
       << ", up |-> " << (r.up ? "TRUE" : "FALSE") << ", failed |-> " << (r.failed ? "TRUE" : "FALSE")
       << ", mem |-> " << r.mem << ", acked |-> " << r.acked << ", snap |-> " << r.snap << ", log |-> "
       << tla_seq(r.log) << ", floor |-> " << r.floor << ", phase |-> \"" << r.phase << "\", job |-> " << r.job
       << ", ok |-> " << (r.ok ? "TRUE" : "FALSE") << "]";
    return os.str();
}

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
    std::vector<WalkRecord> records;
    std::unique_ptr<Store> store;
    std::map<std::uint64_t, std::shared_ptr<Compaction>> jobs;  // the jobs of the store now open, by model id
    std::uint64_t next_job = 1;
    std::uint64_t acked = 0;
    int crashes = 0;
    // Inside finish the store holds its lock: a record made there reads the files only (and is never observed).
    bool in_finish = false;

    OpenOptions opts;
    opts.auto_compact_bytes = 0;
    opts.max_history_entries = 7;
    if (faulty_droptail) opts.journal_fault = Journal::Fault::DropCompactionTail;

    const auto record = [&](const std::string& op, bool observed, std::uint64_t job = 0, bool ok = true) {
        WalkRecord r;
        r.op = op;
        r.observed = observed;
        r.job = job;
        r.ok = ok;
        r.acked = acked;
        observe(mem, wfs.dead || in_finish ? nullptr : store.get(), r);
        records.push_back(std::move(r));
    };
    // Observe the last record again, now that the call it was made in has returned.
    const auto observe_last = [&]() {
        WalkRecord& r = records.back();
        r.observed = true;
        r.acked = acked;
        observe(mem, store.get(), r);
    };
    // The process dies: every pending directory operation is kept or dropped at random.
    const auto crash_files = [&]() {
        MemFs::CrashPlan plan;
        for (std::uint64_t k = 0; k < mem.pending_dir_op_count(); ++k) plan.keep_dir_ops.push_back(rng.below(2) == 0);
        mem.crash(plan);
        ++crashes;
    };
    const auto commit_once = [&]() -> bool {
        if (store->seq() >= kMaxTx) return false;
        const std::uint64_t i = store->seq() + 1;
        const Status cs = store->transact([&](Transaction& tx) {
            const std::string key = "k" + std::to_string(i % 5);
            if (i % 9 == 0) return tx.erase("t", key);
            return tx.put("t", key, Bytes(static_cast<std::size_t>(1 + i % 13), static_cast<std::uint8_t>(i)));
        });
        if (!cs.is_ok()) {
            std::fprintf(stderr, "walk: commit refused: %s\n", cs.message().c_str());
            std::exit(1);
        }
        acked = store->seq();
        record("commit", true);
        return true;
    };
    const auto some_commits = [&]() {
        const std::uint64_t n = rng.below(3);
        for (std::uint64_t k = 0; k < n; ++k) (void)commit_once();
    };
    const auto current_id = [&]() -> std::uint64_t {
        const auto cur = store->current_compaction();
        for (const auto& [id, job] : jobs) {
            if (job == cur) return id;
        }
        return 0;
    };
    const auto drop_store = [&]() {
        store->abandon_lock_for_test();
        store.reset();
        jobs.clear();
        wfs.dead = false;
        wfs.fail_syncdir_in = 0;
    };
    {
        WalkRecord init;  // the model's Init: no step leads to it
        init.op = "init";
        init.observed = true;
        records.push_back(std::move(init));
    }
    int guard = 0;
    while (static_cast<int>(records.size()) - 1 < steps && ++guard < steps * 20) {
        if (store == nullptr) {
            const Status os = Store::open(wfs, kDir, opts, store);
            if (!os.is_ok()) {
                std::fprintf(stderr, "walk: open refused: %s\n", os.message().c_str());
                if (faulty_droptail) std::fprintf(stderr, "walk: stopped early: the fault lost data\n");
                store.reset();
                record("open", true);
                break;  // the model has no step for a refused open: TLC fails the trace here
            }
            record("open", true);
            continue;
        }
        if (store->failed()) {  // fail-stop, as the engine does
            crash_files();
            drop_store();
            record("crash", true);
            continue;
        }

        const std::uint64_t choice = rng.below(100);
        const std::uint64_t cur_id = current_id();
        const auto cur = cur_id != 0 ? jobs[cur_id] : nullptr;
        const bool can_crash = crashes < kMaxCrash - 3;

        if (choice < 34) {
            (void)commit_once();
        } else if (choice < 46) {
            if (next_job >= kMaxJobs) continue;
            std::shared_ptr<Compaction> job;
            if (!store->begin_compaction(job).is_ok()) continue;
            jobs[next_job] = job;
            record("begin", true, next_job);
            ++next_job;
        } else if (choice < 62) {
            if (cur == nullptr || cur->phase() != Compaction::Phase::Queued || cur->abandoned()) continue;
            const std::uint64_t fault = rng.below(10);  // 0: snapshot.tmp write fails; 1: sync fails; 2: crash
            bool crashed = false;
            wfs.hook = [&](const char* op, const std::string& name, bool ok) {
                if (std::strcmp(op, "write") == 0 && name == "snapshot.tmp") {
                    if (!ok) {
                        record("build_start", false, cur_id);
                        record("build_fail", false, cur_id);
                        return;
                    }
                    record("build_start", true, cur_id);
                    some_commits();
                } else if (std::strcmp(op, "rename") == 0 && name == "snapshot") {
                    record("build_rename", true, cur_id);
                    if (fault == 2 && can_crash) {
                        // Dies with the rename not yet synced.
                        record("build_sync", false, cur_id, false);
                        crash_files();
                        wfs.dead = true;
                        crashed = true;
                        record("crash", true);
                        return;
                    }
                    some_commits();
                    if (fault == 1) wfs.fail_syncdir_in = 1;
                } else if (std::strcmp(op, "syncdir") == 0) {
                    record("build_sync", ok, cur_id, ok);
                    if (ok) some_commits();
                } else if (std::strcmp(op, "write") == 0 && name == "log.new" && ok) {
                    record("build_copy", false, cur_id);
                }
            };
            if (fault == 0) mem.fail_next_write(1);
            (void)cur->run();
            mem.clear_faults();
            wfs.hook = nullptr;
            wfs.fail_syncdir_in = 0;
            if (crashed) {
                drop_store();
                continue;
            }
            observe_last();
        } else if (choice < 80) {
            if (cur == nullptr) continue;
            const Compaction::Phase phase = cur->phase();
            if (phase == Compaction::Phase::Failed || phase == Compaction::Phase::Stopped) {
                (void)store->finish_compaction(cur);
                record("finish_unbuilt", true);
                continue;
            }
            if (phase != Compaction::Phase::Built) continue;
            // 1..3: that directory sync fails; 4..6: die right after that step's operation, before its sync.
            const std::uint64_t fault = rng.below(14);
            const int fail_at = fault >= 1 && fault <= 3 ? static_cast<int>(fault) : 0;
            const int crash_at = can_crash && fault >= 4 && fault <= 6 ? static_cast<int>(fault) - 3 : 0;
            bool appended = false;
            bool crashed = false;
            int syncs = 0;
            const char* step_names[] = {"pub_dropfloor", "pub_swap", "pub_floor"};
            const auto emit_append = [&]() {
                if (!appended) record("pub_append", false, 0, true);
                appended = true;
            };
            const auto die_before_sync = [&](int step) {
                record(step_names[step - 1], false, 0, false);
                crash_files();
                wfs.dead = true;
                crashed = true;
                record("crash", true);
            };
            if (fail_at == 1) wfs.fail_syncdir_in = 1;
            wfs.hook = [&](const char* op, const std::string& name, bool ok) {
                if (std::strcmp(op, "remove") == 0 && name == "log.floor") {
                    emit_append();
                    if (crash_at == 1) die_before_sync(1);
                } else if (std::strcmp(op, "rename") == 0 && name == "log") {
                    if (crash_at == 2) die_before_sync(2);
                } else if (std::strcmp(op, "rename") == 0 && name == "log.floor") {
                    if (crash_at == 3) die_before_sync(3);
                } else if (std::strcmp(op, "syncdir") == 0) {
                    emit_append();
                    ++syncs;
                    if (syncs <= 3) record(step_names[syncs - 1], false, 0, ok);
                    if (syncs == 1 && fail_at == 2) wfs.fail_syncdir_in = 1;
                    if (syncs == 2 && fail_at == 3) wfs.fail_syncdir_in = 1;
                }
            };
            in_finish = true;
            const Status fs = store->finish_compaction(cur);
            in_finish = false;
            wfs.hook = nullptr;
            wfs.fail_syncdir_in = 0;
            if (crashed) {
                drop_store();
                continue;
            }
            if (!fs.is_ok() && !store->failed()) {
                std::fprintf(stderr, "walk: publish failed and did not fail the store: %s\n", fs.message().c_str());
                return 1;
            }
            if (fs.is_ok() && syncs < 3) {
                emit_append();
                if (syncs < 2) {
                    std::fprintf(stderr, "walk: publish made %d directory syncs\n", syncs);
                    return 1;
                }
                record("pub_floor", false, 0, true);  // an empty new log needs no floor
            }
            observe_last();
        } else if (choice < 88) {
            std::vector<std::uint64_t> open_ids;
            for (const auto& [id, job] : jobs) {
                if (!job->abandoned() && job->phase() != Compaction::Phase::Stopped) open_ids.push_back(id);
            }
            if (open_ids.empty()) continue;
            const std::uint64_t id = open_ids[rng.below(open_ids.size())];
            store->abandon_compaction(jobs[id]);
            record("abandon", true, id);
        } else if (choice < 96) {
            if (!can_crash) continue;
            crash_files();
            drop_store();
            record("crash", true);
        } else {
            if (!can_crash) continue;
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
    for (std::size_t i = 0; i < records.size(); ++i) {
        std::fprintf(f, "  %s%s\n", format(records[i]).c_str(), (i + 1 < records.size()) ? "," : "");
    }
    std::fprintf(f, ">>\n====\n");
    if (std::fclose(f) != 0) return 1;
    std::printf("records %zu\n", records.empty() ? 0 : records.size() - 1);
    return 0;
}
