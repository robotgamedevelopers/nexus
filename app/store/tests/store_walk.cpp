// Seeded trace walk of the real nexus::app::store::Store over MemFs for TLC validation
// against app/store/models/AppStoreTrace.tla.
//
// Usage:
//   app_store_walk SEED STEPS OUT.tla [--faulty-watchbefore|--faulty-ignoremid]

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

// Recording wrapper around MemFs: intercepts exact append/sync/compact steps and can simulate a sudden
// process crash (abandoning in-memory Store state and applying MemFs::CrashPlan) right at a chosen step.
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
        return inner_.write_new(path, data);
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
    Status sync_dir(const std::string& dir) override {
        if (fail_sync_dir_) return Status::failed("walk: injected directory sync failure");
        return inner_.sync_dir(dir);
    }
    // Row 3.8 (ENG-4): the commit's floor publish fails at its directory sync (store_test.cpp DirectorySync stage),
    // so the batch is in the synced log and the commit's outcome is uncertain.
    void fail_sync_dir(bool on) { fail_sync_dir_ = on; }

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

    std::function<void()> on_sync_fail;
    std::function<void(const std::string&, const std::string&)> on_rename_;

private:
    class WalkAppend : public AppendFile {
    public:
        WalkAppend(WalkFs& wfs, std::unique_ptr<AppendFile> base) : wfs_(wfs), base_(std::move(base)) {}
        Status size(std::uint64_t& bytes) const override { return base_->size(bytes); }
        Status append(ByteSpan data) override {
            Status s = base_->append(data);
            if (s.is_ok() && wfs_.crash_kind_ == 1) {
                wfs_.crash_kind_ = 0;
                wfs_.crashed_ = true;
                wfs_.inner_.crash(wfs_.crash_plan_);
                return Status::failed("simulated sudden crash before sync");
            }
            return s;
        }
        Status sync() override {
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
    bool fail_sync_dir_ = false;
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
                // Check history for most recent Erase version matching AppStore.tla ApplyOps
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

struct TraceWriter {
    std::vector<std::string> records;

    void push(const std::string& op, const std::string& p, bool observed, std::uint64_t mem_seq,
              const std::string& st, const std::string& open_p, bool refused, const std::string& lock_p,
              std::size_t watch_count, std::uint64_t seq = 0, const std::string& ops = "[k1 |-> -1, k2 |-> -1]",
              int min_maj = 1, int minor = 0, bool watch_early = false, bool torn = false,
              const std::string& told = "none") {
        std::ostringstream os;
        os << "[op |-> \"" << op << "\", "
           << "p |-> \"" << p << "\", "
           << "observed |-> " << (observed ? "TRUE" : "FALSE") << ", "
           << "memSeq |-> " << mem_seq << ", "
           << "state |-> " << st << ", "
           << "open |-> \"" << open_p << "\", "
           << "refused |-> " << (refused ? "TRUE" : "FALSE") << ", "
           << "lock |-> \"" << lock_p << "\", "
           << "watches |-> " << watch_count << ", "
           << "seq |-> " << seq << ", "
           << "ops |-> " << ops << ", "
           << "minMaj |-> " << min_maj << ", "
           << "minor |-> " << minor << ", "
           << "watchEarly |-> " << (watch_early ? "TRUE" : "FALSE") << ", "
           << "torn |-> " << (torn ? "TRUE" : "FALSE") << ", "
           << "told |-> \"" << told << "\"]";
        records.push_back(os.str());
    }
};

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        std::fprintf(stderr, "usage: %s SEED STEPS OUT.tla [--faulty-KIND]\n", argv[0]);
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
    tw.push("start", "none", true, 0, empty_state, "none", false, "none", 0);

    auto open_proc = [&](const std::string& p) -> bool {
        tw.push("lock", p, false, 0, empty_state, "none", false, p, watches_seen);
        lock_p = p;

        OpenOptions opts;
        opts.max_history_entries = 10000;
        opts.auto_compact_bytes = 0;
        if (faulty == "watchbefore") {
            opts.fault_watch_before_sync = true;
        } else if (faulty == "ignoremid") {
            opts.journal_fault = Journal::Fault::IgnoreMidCorrupt;
        }
        Status s = Store::open(wfs, kDir, opts, store);
        if (!s.is_ok()) {
            tw.push("open", p, true, 0, empty_state, "none", true, p, watches_seen);
            tw.push("unlock", p, true, 0, empty_state, "none", true, "none", watches_seen);
            lock_p = "none";
            open_p = "none";
            store.reset();
            return false;
        }
        open_p = p;
        store->watch(WatchFilter{}, [&](const WatchBatch&) { ++watches_seen; });
        tw.push("open", p, true, store->seq(), state_record(store.get()), open_p, false, lock_p, watches_seen);
        return true;
    };

    // failstop: the store failed, so the process exits (AppStore FailStop) rather than closing cleanly.
    auto close_proc = [&](const char* op = "unlock") {
        if (lock_p == "none") return;
        const std::string p = lock_p;
        if (store != nullptr) {
            (void)store->close();
            store.reset();
        }
        lock_p = "none";
        open_p = "none";
        tw.push(op, p, true, 0, empty_state, "none", false, "none", watches_seen);
    };

    bool mid_corrupt_injected = false;
    bool did_compact_this_round = false;

    for (int iter = 0; static_cast<int>(tw.records.size() - 1) < min_steps && iter < min_steps * 4; ++iter) {
        if (mid_corrupt_injected) {
            // Re-establish clean store state after proving mid-log corruption refusal.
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
            tw.push("midcorrupt", "none", true, 0, empty_state, "none", false, "none", watches_seen);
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
            const std::uint64_t next_seq = store->seq() + 1;
            const std::string ops_s = ops_record(v1, v2);
            const bool do_torn_crash = (choice < 8) && faulty.empty();
            const bool do_sync_fail = (!do_torn_crash && choice >= 8 && choice < 13 && faulty.empty());
            const bool do_dir_fail = (choice >= 13 && choice < 17 && faulty.empty());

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
            } else if (do_dir_fail) {
                wfs.fail_sync_dir(true);
            }

            // Record begin before sync
            const bool watch_early = (faulty == "watchbefore");
            tw.push("begin", open_p, false, store->seq(), state_record(store.get()), open_p, false, lock_p,
                    watches_seen, next_seq, ops_s, 1, 0, watch_early);

            auto tx = store->begin();
            if (v1 == 0) (void)tx->erase("t", "k1");
            else (void)tx->put("t", "k1", {static_cast<std::uint8_t>(v1)});
            if (v2 == 0) (void)tx->erase("t", "k2");
            else (void)tx->put("t", "k2", {static_cast<std::uint8_t>(v2)});

            Status cs = tx->commit();
            wfs.clear_crash();
            wfs.fail_sync_dir(false);
            mem.clear_faults();
            // What the code told its caller, checked by AppStoreTrace against what the model tells for the outcome.
            const std::string told = cs.code() == Status::Code::Uncertain ? "uncertain"
                                     : cs.is_ok()                         ? "ok"
                                                                          : "failed";

            if (wfs.crashed_this_op()) {
                wfs.reset_crashed();
                // Abandon Store without normal close/release (OS crash dropped lock & memory)
                store->abandon_lock_for_test();
                store.reset();
                lock_p = "none";
                open_p = "none";
                tw.push("crash", "none", true, 0, empty_state, "none", false, "none", watches_seen,
                        0, "[k1 |-> -1, k2 |-> -1]", 1, 0, false, true);
            } else if (!cs.is_ok() && do_dir_fail) {
                // SyncUncertain: the batch is in the synced log, the store failed, memory does not have it yet
                tw.push("syncuncertain", open_p, true, store->seq(), state_record(store.get()), open_p, false, lock_p,
                        watches_seen, 0, "[k1 |-> -1, k2 |-> -1]", 1, 0, false, false, told);
                close_proc("failstop");
            } else if (!cs.is_ok()) {
                // SyncFail: store failed in-memory, log trimmed to durable bytes
                tw.push("syncfail", open_p, true, store->seq(), state_record(store.get()), open_p, false, lock_p,
                        watches_seen, 0, "[k1 |-> -1, k2 |-> -1]", 1, 0, false, false, told);
                close_proc("failstop");
            } else {
                tw.push("sync", open_p, true, store->seq(), state_record(store.get()), open_p, false, lock_p,
                        watches_seen);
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
            bool wrote_snap = false;
            bool renamed_snap = false;
            wfs.on_rename_ = [&](const std::string& from, const std::string& to) {
                if (name_of(from) == "snapshot.tmp" && name_of(to) == "snapshot") {
                    wrote_snap = true;
                    renamed_snap = true;
                }
            };
            Status cs = store->compact();
            wfs.on_rename_ = nullptr;
            wfs.clear_crash();
            mem.clear_faults();

            if (wfs.crashed_this_op()) {
                wfs.reset_crashed();
                tw.push("compact_write", open_p, false, store->seq(), state_record(store.get()), open_p, false, lock_p, watches_seen);
                tw.push("compact_rename", open_p, false, store->seq(), state_record(store.get()), open_p, false, lock_p, watches_seen);
                store->abandon_lock_for_test();
                store.reset();
                lock_p = "none";
                open_p = "none";
                tw.push("crash", "none", true, 0, empty_state, "none", false, "none", watches_seen);
            } else if (cs.is_ok()) {
                (void)wrote_snap;
                (void)renamed_snap;
                tw.push("compact_write", open_p, false, store->seq(), state_record(store.get()), open_p, false, lock_p, watches_seen);
                tw.push("compact_rename", open_p, false, store->seq(), state_record(store.get()), open_p, false, lock_p, watches_seen);
                tw.push("compact_swap", open_p, true, store->seq(), state_record(store.get()), open_p, false, lock_p, watches_seen);
                did_compact_this_round = true;
            }
        } else {
            // Clean close / process switch or clean crash
            if (rng.below(2) == 0) {
                close_proc();
            } else {
                store->abandon_lock_for_test();
                store.reset();
                mem.clean_reboot();
                lock_p = "none";
                open_p = "none";
                tw.push("crash", "none", true, 0, empty_state, "none", false, "none", watches_seen);
            }
        }
    }

    // Write AppStoreTraceData.tla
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
