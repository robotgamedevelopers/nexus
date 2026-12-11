// Seeded trace walk of the real nexus::app::store::Store over MemFs for TLC validation
// against app/store/models/AppStoreTrace.tla.
//
// Usage:
//   app_store_walk SEED STEPS OUT.tla [--faulty-watchbefore|--faulty-ignoremid|--faulty-nolock]

#include "store.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::store;

const char* kDir = "s";

// Recording wrapper around MemFs: intercepts exact append/sync/write/rename steps and can simulate
// a sudden process crash (abandoning in-memory Store state and applying MemFs::CrashPlan).
class WalkFs : public Fs {
public:
    explicit WalkFs(MemFs& inner) : inner_(inner) {}

    void arm_crash(int on_op_kind, MemFs::CrashPlan plan) {
        // 1 = after append before sync; 2 = after rename snapshot before swap log
        crash_kind_ = on_op_kind;
        crash_plan_ = std::move(plan);
    }
    void clear_crash() { crash_kind_ = 0; }
    bool crashed_this_op() const { return crashed_; }
    void reset_crashed() { crashed_ = false; }

    Status make_dir(const std::string& dir) override { return inner_.make_dir(dir); }
    Status list(const std::string& dir, std::vector<std::string>& names) override { return inner_.list(dir, names); }
    Status read_whole(const std::string& path, Bytes& out) override { return inner_.read_whole(path, out); }
    Status write_new(const std::string& path, ByteSpan data) override {
        Status s = inner_.write_new(path, data);
        if (s.is_ok() && on_write_new_) {
            on_write_new_(path);
        }
        return s;
    }
    Status rename(const std::string& from, const std::string& to) override {
        Status s = inner_.rename(from, to);
        if (s.is_ok() && on_rename_) {
            on_rename_(from, to);
        }
        if (s.is_ok() && crash_kind_ == 2 && name_of(to) == "snapshot") {
            crash_kind_ = 0;
            crashed_ = true;
            inner_.crash(crash_plan_);
            return Status::failed("simulated sudden crash after snapshot rename");
        }
        return s;
    }
    Status remove(const std::string& path) override { return inner_.remove(path); }
    Status sync_dir(const std::string& dir) override { return inner_.sync_dir(dir); }

    Status open_append(const std::string& path, std::unique_ptr<AppendFile>& out,
                       std::uint64_t* size_out) override {
        std::unique_ptr<AppendFile> base;
        Status s = inner_.open_append(path, base, size_out);
        if (!s.is_ok()) return s;
        out = std::make_unique<WalkAppend>(*this, std::move(base));
        return Status::ok();
    }

    Status truncate_and_sync(const std::string& path, std::uint64_t bytes) override {
        if (crashed_) return Status::failed("dead after crash");
        return inner_.truncate_and_sync(path, bytes);
    }
    Status lock(const std::string& dir, LockMode mode, std::unique_ptr<FileLock>& out) override {
        return inner_.lock(dir, mode, out);
    }
    Status adopt_lock(const std::string& dir, int descriptor, std::unique_ptr<FileLock>& out) override {
        return inner_.adopt_lock(dir, descriptor, out);
    }

    std::function<void()> on_after_append_;
    std::function<void()> on_before_sync_;
    std::function<void()> on_sync_fail;
    std::function<void(const std::string&)> on_write_new_;
    std::function<void(const std::string&, const std::string&)> on_rename_;

private:
    class WalkAppend : public AppendFile {
    public:
        WalkAppend(WalkFs& wfs, std::unique_ptr<AppendFile> base) : wfs_(wfs), base_(std::move(base)) {}
        Status append(ByteSpan data) override {
            Status s = base_->append(data);
            if (s.is_ok() && wfs_.on_after_append_) {
                wfs_.on_after_append_();
            }
            if (s.is_ok() && wfs_.crash_kind_ == 1) {
                wfs_.crash_kind_ = 0;
                wfs_.crashed_ = true;
                wfs_.inner_.crash(wfs_.crash_plan_);
                return Status::failed("simulated sudden crash before sync");
            }
            return s;
        }
        Status sync() override {
            if (wfs_.on_before_sync_) {
                wfs_.on_before_sync_();
            }
            Status s = base_->sync();
            if (!s.is_ok() && wfs_.on_sync_fail) {
                wfs_.on_sync_fail();
            }
            return s;
        }

    private:
        WalkFs& wfs_;
        std::unique_ptr<AppendFile> base_;
    };

    MemFs& inner_;
    int crash_kind_ = 0;
    MemFs::CrashPlan crash_plan_;
    bool crashed_ = false;
};

std::string state_record(const Store* store) {
    auto fmt_k = [&](const char* k) -> std::string {
        int val = 0;
        std::uint64_t ver = 0;
        if (store != nullptr) {
            auto r = store->get("t", k);
            if (r.has_value()) {
                val = r->value.empty() ? 1 : static_cast<int>(r->value[0]);
                ver = r->version;
            } else {
                auto hist = store->history("t", k, 0, 10000);
                if (!hist.empty()) {
                    ver = hist.back().tx_seq;
                }
            }
        }
        return "[val |-> " + std::to_string(val) + ", ver |-> " + std::to_string(ver) + "]";
    };
    return "[k1 |-> " + fmt_k("k1") + ", k2 |-> " + fmt_k("k2") + "]";
}

std::string ops_record(int v1, int v2) {
    return "[k1 |-> " + std::to_string(v1) + ", k2 |-> " + std::to_string(v2) + "]";
}

std::string history_record(const Store* store) {
    if (store == nullptr) return "<<>>";
    const auto hist = store->history("", "", 0, 10000);
    if (hist.empty()) return "<<>>";

    std::ostringstream os;
    os << "<<";
    std::size_t i = 0;
    bool first = true;
    while (i < hist.size()) {
        const std::uint64_t s = hist[i].tx_seq;
        int v1 = -1;
        int v2 = -1;
        while (i < hist.size() && hist[i].tx_seq == s) {
            const int v = (hist[i].op == HistoryOp::Erase)
                              ? 0
                              : (hist[i].value.empty() ? 1 : static_cast<int>(hist[i].value[0]));
            if (hist[i].key == "k1") v1 = v;
            else if (hist[i].key == "k2") v2 = v;
            ++i;
        }
        if (!first) os << ", ";
        first = false;
        os << "[seq |-> " << s << ", ops |-> " << ops_record(v1, v2) << "]";
    }
    os << ">>";
    return os.str();
}

struct DiskSnapshotObs {
    bool has_snap = false;
    std::uint64_t snap_seq = 0;
    bool log_empty = true;
};

DiskSnapshotObs observe_disk(MemFs& mem) {
    DiskSnapshotObs obs;
    std::vector<std::string> names;
    if (mem.list(kDir, names).is_ok()) {
        if (std::find(names.begin(), names.end(), "snapshot") != names.end()) {
            Bytes snap;
            if (mem.read_whole(std::string(kDir) + "/snapshot", snap).is_ok() &&
                snap.size() >= Journal::kSnapshotHeaderBytes) {
                obs.has_snap = true;
                obs.snap_seq = get_u64(snap.data() + 8);
            }
        }
    }
    obs.log_empty = (mem.durable_size(std::string(kDir) + "/log") == 0);
    return obs;
}

struct TraceWriter {
    std::vector<std::string> records;

    void push(const std::string& op, const std::string& p, bool observed, std::uint64_t mem_seq,
              const std::string& st, const std::string& hist, const std::string& open_p, bool refused,
              bool failed, const std::string& lock_p, std::size_t watch_count, const DiskSnapshotObs& disk,
              std::uint64_t seq = 0, const std::string& ops = "[k1 |-> -1, k2 |-> -1]",
              int min_maj = 1, int minor = 0, bool watch_early = false, bool torn = false) {
        std::ostringstream os;
        os << "[op |-> \"" << op << "\", "
           << "p |-> \"" << p << "\", "
           << "observed |-> " << (observed ? "TRUE" : "FALSE") << ", "
           << "memSeq |-> " << mem_seq << ", "
           << "state |-> " << st << ", "
           << "history |-> " << hist << ", "
           << "open |-> \"" << open_p << "\", "
           << "refused |-> " << (refused ? "TRUE" : "FALSE") << ", "
           << "failed |-> " << (failed ? "TRUE" : "FALSE") << ", "
           << "lock |-> \"" << lock_p << "\", "
           << "watches |-> " << watch_count << ", "
           << "hasSnap |-> " << (disk.has_snap ? "TRUE" : "FALSE") << ", "
           << "snapSeq |-> " << disk.snap_seq << ", "
           << "logEmpty |-> " << (disk.log_empty ? "TRUE" : "FALSE") << ", "
           << "seq |-> " << seq << ", "
           << "ops |-> " << ops << ", "
           << "minMaj |-> " << min_maj << ", "
           << "minor |-> " << minor << ", "
           << "watchEarly |-> " << (watch_early ? "TRUE" : "FALSE") << ", "
           << "torn |-> " << (torn ? "TRUE" : "FALSE") << "]";
        records.push_back(os.str());
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s SEED STEPS OUT.tla [--faulty-watchbefore|--faulty-ignoremid|--faulty-nolock]\n", argv[0]);
        return 1;
    }
    const std::uint64_t seed = std::strtoull(argv[1], nullptr, 10);
    const int min_steps = std::atoi(argv[2]);
    const std::string out_path = argv[3];
    std::string faulty;
    if (argc > 4 && std::strncmp(argv[4], "--faulty-", 9) == 0) {
        faulty = argv[4] + 9;
    }

    Rng rng(seed == 0 ? 1 : seed);
    MemFs mem;
    WalkFs wfs(mem);
    TraceWriter tw;

    std::size_t watches_seen = 0;
    std::string lock_p = "none";
    std::string open_p = "none";
    std::unique_ptr<Store> store;
    const std::string empty_state = state_record(nullptr);
    const DiskSnapshotObs init_disk;
    tw.push("start", "none", true, 0, empty_state, "<<>>", "none", false, false, "none", 0, init_disk);

    auto open_proc = [&](const std::string& p) -> bool {
        OpenOptions opts;
        opts.max_history_entries = 10000;
        opts.auto_compact_bytes = 0;
        if (faulty == "watchbefore") {
            opts.fault_watch_before_sync = true;
        } else if (faulty == "ignoremid") {
            opts.journal_fault = Journal::Fault::IgnoreMidCorrupt;
        } else if (faulty == "nolock") {
            opts.fault_skip_lock = true;
        }
        Status s = Store::open(wfs, kDir, opts, store);
        const bool got_lock = mem.is_locked_exclusive(kDir);
        const DiskSnapshotObs pre_disk = observe_disk(mem);
        if (got_lock) {
            lock_p = p;
            tw.push("lock", p, false, 0, empty_state, "<<>>", "none", false, false, p, watches_seen, pre_disk);
        }
        if (!s.is_ok()) {
            const std::string cur_lock = mem.is_locked_exclusive(kDir) ? p : "none";
            tw.push("open", p, true, 0, empty_state, "<<>>", "none", true, false, cur_lock, watches_seen, observe_disk(mem));
            store.reset();
            if (!mem.is_locked_exclusive(kDir)) {
                lock_p = "none";
                tw.push("unlock", p, true, 0, empty_state, "<<>>", "none", true, false, "none", watches_seen, observe_disk(mem));
            }
            open_p = "none";
            return false;
        }
        open_p = p;
        store->watch(WatchFilter{}, [&](const WatchBatch&) { ++watches_seen; });
        const std::string cur_lock = mem.is_locked_exclusive(kDir) ? p : "none";
        tw.push("open", p, true, store->seq(), state_record(store.get()), history_record(store.get()),
                open_p, false, false, cur_lock, watches_seen, observe_disk(mem));
        return true;
    };

    auto close_proc = [&]() {
        if (lock_p == "none" && open_p == "none") return;
        const std::string p = (lock_p != "none") ? lock_p : open_p;
        if (store != nullptr) {
            (void)store->close();
            store.reset();
        }
        open_p = "none";
        const bool still_locked = mem.is_locked_exclusive(kDir);
        if (!still_locked) {
            lock_p = "none";
            tw.push("unlock", p, true, 0, empty_state, "<<>>", "none", false, false, "none", watches_seen, observe_disk(mem));
        }
    };

    bool mid_corrupt_injected = false;
    bool did_compact_this_round = false;

    for (int iter = 0; static_cast<int>(tw.records.size() - 1) < min_steps && iter < min_steps * 4; ++iter) {
        if (mid_corrupt_injected) {
            break;
        }

        if (open_p == "none") {
            const std::string p = (rng.below(2) == 0) ? "p1" : "p2";
            if (!open_proc(p)) {
                break;
            }
            continue;
        }

        if (faulty == "ignoremid" && !mid_corrupt_injected &&
            static_cast<int>(tw.records.size()) >= min_steps - 2 && store->log_bytes() >= 70) {
            close_proc();
            mem.corrupt_durable(std::string(kDir) + "/log", 33, 0x5Au);
            mid_corrupt_injected = true;
            tw.push("midcorrupt", "none", true, 0, empty_state, "<<>>", "none", false, false, "none", watches_seen, observe_disk(mem));
            (void)open_proc("p1");
            continue;
        }

        const std::uint64_t choice = rng.below(100);

        if (choice < 55 && store->seq() < 190) {
            int v1 = static_cast<int>(rng.below(3)); // 0=erase, 1..2=put
            int v2 = static_cast<int>(rng.below(3));
            if (v1 == 0 && v2 == 0) {
                v1 = 1;
            }
            const std::uint64_t pre_seq = store->seq();
            const std::uint64_t next_seq = pre_seq + 1;
            const std::string pre_state = state_record(store.get());
            const std::string pre_hist = history_record(store.get());
            const DiskSnapshotObs pre_disk = observe_disk(mem);
            const std::string ops_s = ops_record(v1, v2);
            const bool do_torn_crash = (choice < 8) && faulty.empty();
            const bool do_sync_fail = (!do_torn_crash && choice >= 8 && choice < 13 && faulty.empty());

            if (do_torn_crash) {
                MemFs::CrashPlan plan;
                plan.tail_fate = (rng.below(2) == 0) ? MemFs::TailFate::KeepTornPrefix
                                                     : MemFs::TailFate::CorruptTornTail;
                plan.keep_unsynced_bytes = 5 + rng.below(20);
                plan.corrupt_offset_from_durable = 1;
                wfs.arm_crash(1, plan);
            } else if (do_sync_fail) {
                mem.fail_next_sync(1);
                wfs.on_sync_fail = [&]() {};
            }

            const std::size_t watches_before = watches_seen;
            bool watch_before_sync = false;
            wfs.on_after_append_ = [&]() {
                if (watches_seen > watches_before) watch_before_sync = true;
            };
            wfs.on_before_sync_ = [&]() {
                if (watches_seen > watches_before) watch_before_sync = true;
            };

            auto tx = store->begin();
            if (v1 == 0) (void)tx->erase("t", "k1");
            else (void)tx->put("t", "k1", {static_cast<std::uint8_t>(v1)});
            if (v2 == 0) (void)tx->erase("t", "k2");
            else (void)tx->put("t", "k2", {static_cast<std::uint8_t>(v2)});

            Status cs = tx->commit();
            wfs.on_after_append_ = nullptr;
            wfs.on_before_sync_ = nullptr;
            wfs.clear_crash();
            mem.clear_faults();

            if (wfs.crashed_this_op() && watches_seen > watches_before) {
                watch_before_sync = true;
            }
            const std::size_t watches_after_begin = watch_before_sync ? watches_seen : watches_before;
            tw.push("begin", open_p, false, pre_seq, pre_state, pre_hist, open_p, false, false, lock_p,
                    watches_after_begin, pre_disk, next_seq, ops_s, 1, 0, watch_before_sync);

            if (wfs.crashed_this_op()) {
                wfs.reset_crashed();
                store->abandon_lock_for_test();
                store.reset();
                lock_p = "none";
                open_p = "none";
                tw.push("crash", "none", true, 0, empty_state, "<<>>", "none", false, false,
                        mem.is_locked_exclusive(kDir) ? lock_p : "none", watches_seen, observe_disk(mem),
                        0, "[k1 |-> -1, k2 |-> -1]", 1, 0, false, true);
            } else if (!cs.is_ok()) {
                // Probe real Store to verify failed_ prevents subsequent commits.
                auto probe_tx = store->begin();
                Status ps = probe_tx->put("t", "k1", {1});
                Status pcs = ps.is_ok() ? probe_tx->commit() : ps;
                const bool store_failed = (pcs.code() == Status::Code::Failed);
                const std::string cur_lock = mem.is_locked_exclusive(kDir) ? lock_p : "none";
                tw.push("syncfail", open_p, true, store->seq(), state_record(store.get()), history_record(store.get()),
                        open_p, false, store_failed, cur_lock, watches_seen, observe_disk(mem));
                close_proc();
            } else {
                const std::string cur_lock = mem.is_locked_exclusive(kDir) ? lock_p : "none";
                tw.push("sync", open_p, true, store->seq(), state_record(store.get()), history_record(store.get()),
                        open_p, false, false, cur_lock, watches_seen, observe_disk(mem));
                did_compact_this_round = false;
            }
        } else if (choice < 72 && store->seq() > 0 && !did_compact_this_round && store->log_bytes() > 0 &&
                   faulty.empty()) {
            const bool crash_mid_compact = (rng.below(4) == 0);
            if (crash_mid_compact) {
                MemFs::CrashPlan plan;
                plan.keep_dir_ops = {true, true}; // snapshot renamed, log still old
                wfs.arm_crash(2, plan);
            }
            bool saw_write_snap = false;
            bool saw_rename_snap = false;
            bool saw_swap_log = false;
            wfs.on_write_new_ = [&](const std::string& path) {
                if (name_of(path) == "snapshot.tmp") {
                    saw_write_snap = true;
                }
            };
            wfs.on_rename_ = [&](const std::string& from, const std::string& to) {
                if (name_of(from) == "snapshot.tmp" && name_of(to) == "snapshot") {
                    saw_rename_snap = true;
                }
                if (name_of(from) == "log.new" && name_of(to) == "log") {
                    saw_swap_log = true;
                }
            };
            Status cs = store->compact();
            wfs.on_write_new_ = nullptr;
            wfs.on_rename_ = nullptr;
            wfs.clear_crash();
            mem.clear_faults();

            const std::uint64_t cseq = store->seq();
            const std::string cst = state_record(store.get());
            const std::string chist = history_record(store.get());
            const std::string cur_lock = mem.is_locked_exclusive(kDir) ? lock_p : "none";
            const DiskSnapshotObs disk_now = observe_disk(mem);

            if (wfs.crashed_this_op()) {
                wfs.reset_crashed();
                if (saw_write_snap) {
                    tw.push("compact_write", open_p, false, cseq, cst, chist, open_p, false, false, cur_lock, watches_seen, disk_now);
                }
                if (saw_rename_snap) {
                    tw.push("compact_rename", open_p, false, cseq, cst, chist, open_p, false, false, cur_lock, watches_seen, disk_now);
                }
                if (saw_swap_log) {
                    tw.push("compact_swap", open_p, false, cseq, cst, chist, open_p, false, false, cur_lock, watches_seen, disk_now);
                }
                store->abandon_lock_for_test();
                store.reset();
                lock_p = "none";
                open_p = "none";
                tw.push("crash", "none", true, 0, empty_state, "<<>>", "none", false, false,
                        mem.is_locked_exclusive(kDir) ? lock_p : "none", watches_seen, observe_disk(mem));
            } else if (cs.is_ok()) {
                if (saw_write_snap) {
                    tw.push("compact_write", open_p, false, cseq, cst, chist, open_p, false, false, cur_lock, watches_seen, disk_now);
                }
                if (saw_rename_snap) {
                    tw.push("compact_rename", open_p, false, cseq, cst, chist, open_p, false, false, cur_lock, watches_seen, disk_now);
                }
                if (saw_swap_log) {
                    tw.push("compact_swap", open_p, true, cseq, cst, chist, open_p, false, false, cur_lock, watches_seen, disk_now);
                }
                did_compact_this_round = true;
            }
        } else {
            if (rng.below(2) == 0) {
                close_proc();
            } else {
                store->abandon_lock_for_test();
                store.reset();
                mem.clean_reboot();
                lock_p = "none";
                open_p = "none";
                tw.push("crash", "none", true, 0, empty_state, "<<>>", "none", false, false,
                        mem.is_locked_exclusive(kDir) ? lock_p : "none", watches_seen, observe_disk(mem));
            }
        }
    }

    std::FILE* f = std::fopen(out_path.c_str(), "wb");
    if (f == nullptr) {
        std::fprintf(stderr, "cannot write %s\n", out_path.c_str());
        return 1;
    }
    std::fprintf(f, "---- MODULE AppStoreTraceData ----\nEXTENDS Sequences, Integers\n\nTrace == <<\n");
    for (std::size_t i = 0; i < tw.records.size(); ++i) {
        std::fprintf(f, "  %s%s\n", tw.records[i].c_str(), (i + 1 < tw.records.size()) ? "," : "");
    }
    std::fprintf(f, ">>\n====\n");
    if (std::fclose(f) != 0) {
        return 1;
    }
    std::printf("records %zu\n", tw.records.empty() ? 0 : tw.records.size() - 1);
    return 0;
}
