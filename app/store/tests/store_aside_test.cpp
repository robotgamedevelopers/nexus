#include "store.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::store;

int g_checks = 0;

void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(expr)                                      \
    do {                                                 \
        ++g_checks;                                      \
        if (!(expr)) {                                   \
            fail_at(#expr, __LINE__);                    \
        }                                                \
    } while (false)

Bytes bytes_of(const std::string& s) {
    return Bytes(s.begin(), s.end());
}

// A TXB2 frame at `at` is a whole intact batch (header CRC and payload CRC).
bool whole_batch_at(const Bytes& log, std::size_t at) {
    if (log.size() < at + Journal::kBatchHeaderBytes) {
        return false;
    }
    const std::uint8_t* p = log.data() + at;
    if (get_u32(p) != 0x32425854u) {
        return false;
    }
    if (crc32c(ByteSpan(p, 28)) != get_u32(p + 28)) {
        return false;
    }
    const std::uint32_t n = get_u32(p + 20);
    if (static_cast<std::uint64_t>(at) + Journal::kBatchHeaderBytes + n > log.size()) {
        return false;
    }
    const ByteSpan body(p + Journal::kBatchHeaderBytes, n);
    return crc32c(body) == get_u32(p + 24);
}

void expect_log_notice(const RecoveryReport& rep, const std::string& path, std::uint64_t cut_bytes,
                       const char* seq_range) {
    CHECK(rep.notice.find("DAMAGED:") != std::string::npos);
    CHECK(rep.notice.find(path) != std::string::npos);
    CHECK(rep.notice.find(std::to_string(cut_bytes) + " bytes") != std::string::npos);
    CHECK(rep.notice.find(seq_range) != std::string::npos);
}

// Two good batches, then the first payload CRC is flipped. The second frame stays whole.
// Open keeps the prefix (here empty) and the unapplied bytes, and does not apply the hole.
void test_damaged_batch_is_set_aside_and_open_succeeds() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "aside", OpenOptions{}, s).is_ok());
    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "alpha", bytes_of("one")); }).is_ok());
    const std::uint64_t first_end = mem.durable_size("aside/log");
    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "beta", bytes_of("two")); }).is_ok());
    CHECK(s->close().is_ok());
    s.reset();

    Bytes original;
    CHECK(mem.read_whole("aside/log", original).is_ok());
    CHECK(first_end >= Journal::kBatchHeaderBytes);
    CHECK(original.size() > first_end);
    CHECK(whole_batch_at(original, 0));
    CHECK(whole_batch_at(original, static_cast<std::size_t>(first_end)));

    constexpr std::uint64_t kPayloadByte = 33;
    CHECK(kPayloadByte > Journal::kBatchHeaderBytes - 1);
    CHECK(kPayloadByte < first_end);
    mem.corrupt_durable("aside/log", kPayloadByte, 0xFFu);

    Bytes damaged;
    CHECK(mem.read_whole("aside/log", damaged).is_ok());
    CHECK(!whole_batch_at(damaged, 0));
    CHECK(whole_batch_at(damaged, static_cast<std::size_t>(first_end)));

    RecoveryReport rep;
    Status st = Store::open(mem, "aside", OpenOptions{}, s, &rep);
    if (!st.is_ok()) {
        std::fprintf(stderr, "open failed: %s\n", st.message().c_str());
    }
    CHECK(st.is_ok());
    CHECK(s != nullptr);
    CHECK(!s->get("made", "alpha").has_value());
    CHECK(!s->get("made", "beta").has_value());
    CHECK(rep.replayed_batches == 0);
    expect_log_notice(rep, "aside/aside-log-0", damaged.size(), "seq 1 to seq 2");

    Bytes kept;
    CHECK(mem.read_whole("aside/aside-log-0", kept).is_ok());
    CHECK(kept == damaged);
    Bytes live;
    CHECK(mem.read_whole("aside/log", live).is_ok());
    CHECK(live.empty());
    CHECK(s->close().is_ok());
    s.reset();
    RecoveryReport again;
    CHECK(Store::open(mem, "aside", OpenOptions{}, s, &again).is_ok());
    CHECK(again.notice == rep.notice);      // nobody was told yet
    CHECK(s->notice_told().is_ok());
    CHECK(s->close().is_ok());
    mem.clean_reboot();
    again = {};
    CHECK(Store::open(mem, "aside", OpenOptions{}, s, &again).is_ok());
    CHECK(again.notice.empty());
    CHECK(!s->get("made", "alpha").has_value());
    Bytes still_aside;
    CHECK(mem.read_whole("aside/aside-log-0", still_aside).is_ok());
    CHECK(still_aside == damaged);
    CHECK(s->close().is_ok());
    std::printf("  PASS test_damaged_batch_is_set_aside_and_open_succeeds\n");
}

// A good prefix, one damaged batch, then a later whole batch: apply the prefix only.
void test_good_prefix_is_applied_and_the_hole_is_not() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "pref", OpenOptions{}, s).is_ok());
    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "a", bytes_of("one")); }).is_ok());
    const std::uint64_t b1 = mem.durable_size("pref/log");
    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "b", bytes_of("two")); }).is_ok());
    const std::uint64_t b2 = mem.durable_size("pref/log");
    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "c", bytes_of("three")); }).is_ok());
    CHECK(s->close().is_ok());
    s.reset();

    Bytes original;
    CHECK(mem.read_whole("pref/log", original).is_ok());
    CHECK(whole_batch_at(original, 0));
    CHECK(whole_batch_at(original, static_cast<std::size_t>(b1)));
    CHECK(whole_batch_at(original, static_cast<std::size_t>(b2)));
    const std::uint64_t flip = b1 + Journal::kBatchHeaderBytes + 1;
    CHECK(flip < b2);
    mem.corrupt_durable("pref/log", flip, 0xFFu);
    Bytes damaged;
    CHECK(mem.read_whole("pref/log", damaged).is_ok());
    CHECK(whole_batch_at(damaged, 0));
    CHECK(!whole_batch_at(damaged, static_cast<std::size_t>(b1)));
    CHECK(whole_batch_at(damaged, static_cast<std::size_t>(b2)));

    RecoveryReport rep;
    Status st = Store::open(mem, "pref", OpenOptions{}, s, &rep);
    if (!st.is_ok()) {
        std::fprintf(stderr, "prefix open failed: %s\n", st.message().c_str());
    }
    CHECK(st.is_ok());
    CHECK(s->get("made", "a").has_value());
    CHECK(!s->get("made", "b").has_value());
    CHECK(!s->get("made", "c").has_value());
    CHECK(rep.replayed_batches == 1);
    const std::string aside = "pref/aside-log-" + std::to_string(b1);
    expect_log_notice(rep, aside, damaged.size() - b1, "seq 2 to seq 3");

    Bytes live;
    CHECK(mem.read_whole("pref/log", live).is_ok());
    CHECK(live == Bytes(damaged.begin(), damaged.begin() + static_cast<std::ptrdiff_t>(b1)));
    Bytes kept;
    CHECK(mem.read_whole(aside, kept).is_ok());
    CHECK(kept == Bytes(damaged.begin() + static_cast<std::ptrdiff_t>(b1), damaged.end()));
    CHECK(s->close().is_ok());
    s.reset();
    CHECK(Store::open(mem, "pref", OpenOptions{}, s).is_ok());
    CHECK(s->get("made", "a").has_value());
    CHECK(!s->get("made", "b").has_value());
    CHECK(!s->get("made", "c").has_value());
    CHECK(s->close().is_ok());
    std::printf("  PASS test_good_prefix_is_applied_and_the_hole_is_not\n");
}

// Snapshot payload CRC flipped, log empty: open fails. The snapshot and the log stay where they were.
void test_damaged_snapshot_is_refused() {
    MemFs mem;
    OpenOptions opts;
    opts.auto_compact_bytes = 0;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "snap", opts, s).is_ok());
    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "gamma", bytes_of("snap")); }).is_ok());
    CHECK(s->compact().is_ok());
    CHECK(s->close().is_ok());
    s.reset();

    Bytes log;
    CHECK(mem.read_whole("snap/log", log).is_ok());
    CHECK(log.empty());
    const std::uint64_t log_bytes = mem.durable_size("snap/log");
    Bytes snapshot;
    CHECK(mem.read_whole("snap/snapshot", snapshot).is_ok());
    CHECK(snapshot.size() > Journal::kSnapshotHeaderBytes + 1);

    const std::uint64_t flip = Journal::kSnapshotHeaderBytes + 1;
    mem.corrupt_durable("snap/snapshot", flip, 0x5Au);
    Bytes damaged;
    CHECK(mem.read_whole("snap/snapshot", damaged).is_ok());
    CHECK(damaged.size() == snapshot.size());
    CHECK(damaged[static_cast<std::size_t>(flip)] != snapshot[static_cast<std::size_t>(flip)]);

    Status st = Store::open(mem, "snap", opts, s);
    CHECK(!st.is_ok());
    CHECK(s == nullptr);
    CHECK(st.message().find("journal snap:") != std::string::npos);
    CHECK(st.message().find("backup") != std::string::npos);
    CHECK(st.message().find("the snapshot is damaged") != std::string::npos);
    CHECK(st.message().find("not the build") != std::string::npos);

    Bytes still;
    CHECK(mem.read_whole("snap/snapshot", still).is_ok());
    CHECK(still == damaged);
    Bytes log_after;
    CHECK(mem.read_whole("snap/log", log_after).is_ok());
    CHECK(log_after == log);
    CHECK(mem.durable_size("snap/log") == log_bytes);
    Bytes aside;
    CHECK(!mem.read_whole("snap/aside-snapshot", aside).is_ok());
    std::printf("  PASS test_damaged_snapshot_is_refused\n");
}

// A store that is damaged in one way, and what a person may find of each saved change afterwards.
struct Damage {
    const char* name;
    std::function<void(MemFs&)> strike;
};

const std::string kDir = "all";

// Four saved changes: the first `in_snapshot` of them in a snapshot, the rest in the log. ends[i]: the log's length after change i.
MemFs four_changes(int in_snapshot, std::vector<std::uint64_t>& ends) {
    MemFs mem;
    OpenOptions opts;
    opts.auto_compact_bytes = 0;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, kDir, opts, s).is_ok());
    ends.assign(1, 0);
    for (int i = 1; i <= 4; ++i) {
        CHECK(s->transact([&](Transaction& tx) { return tx.put("made", std::to_string(i), bytes_of("change")); }).is_ok());
        if (i == in_snapshot) CHECK(s->compact().is_ok());
        ends.push_back(mem.durable_size(kDir + "/log"));
    }
    CHECK(s->close().is_ok());
    return mem;
}

// Every saved change is there, or the notice names it; and none that follows a missing one is applied.
void expect_told(Store& s, const RecoveryReport& rep, const std::string& what) {
    int missing = 0;
    for (int i = 1; i <= 4; ++i) {
        if (s.get("made", std::to_string(i))) {
            if (missing != 0) std::fprintf(stderr, "%s: change %d without %d\n", what.c_str(), i, missing);
            CHECK(missing == 0);
        } else if (missing == 0) {
            missing = i;
        }
    }
    CHECK(s.seq() == static_cast<std::uint64_t>(missing == 0 ? 4 : missing - 1));
    if (missing == 0) return;
    const std::string from = "saved changes seq " + std::to_string(missing);
    const std::string range = missing == 4 ? from + " could not" : from + " to seq 4 could not";
    const bool said = rep.notice.find(range) != std::string::npos ||
                      rep.notice.find("changes saved last may be missing") != std::string::npos;
    if (!said) std::fprintf(stderr, "%s: change %d on is missing and the notice is: %s\n", what.c_str(), missing, rep.notice.c_str());
    CHECK(said);
}

// Each damage, the open ended at each of its steps by a power cut, or a write or a sync that failed there; then opened again.
void test_no_saved_change_is_lost_silently() {
    int runs = 0;
    for (const int in_snapshot : {0, 1, 2}) {
        std::vector<std::uint64_t> ends;
        const MemFs whole = four_changes(in_snapshot, ends);
        std::vector<Damage> damages;
        for (std::size_t i = 1; i < ends.size(); ++i) {
            if (ends[i] == 0 || static_cast<int>(i) <= in_snapshot) continue;
            const std::uint64_t at = static_cast<int>(i) == in_snapshot + 1 ? 0 : ends[i - 1];
            damages.push_back({"a header", [at](MemFs& m) { m.corrupt_durable(kDir + "/log", at + 9, 0x5Au); }});
            damages.push_back({"a payload", [at](MemFs& m) { m.corrupt_durable(kDir + "/log", at + 33, 0x5Au); }});
            damages.push_back({"cut inside", [at](MemFs& m) { CHECK(m.truncate_and_sync(kDir + "/log", at + 40).is_ok()); }});
            if (at != 0) damages.push_back({"cut before", [at](MemFs& m) { CHECK(m.truncate_and_sync(kDir + "/log", at).is_ok()); }});
        }
        damages.push_back({"the floor", [](MemFs& m) { m.corrupt_durable(kDir + "/log.floor", 5, 0x5Au); }});
        damages.push_back({"the floor and the end", [&](MemFs& m) {
            m.corrupt_durable(kDir + "/log.floor", 5, 0x5Au);
            m.corrupt_durable(kDir + "/log", ends[4] - 1, 0x5Au);
        }});
        for (const Damage& d : damages) {
            for (const int how : {0, 1, 2}) {
                for (int step = 0;; ++step) {
                    MemFs mem = whole;
                    d.strike(mem);
                    int n = 0;
                    bool struck = false;
                    if (how == 0) {
                        mem.set_step_observer([&](const char*, const std::string&) {
                            if (n++ == step) {
                                struck = true;
                                mem.kill();
                            }
                        });
                    } else if (how == 1) {
                        mem.fail_next_write(step + 1);
                    } else {
                        mem.fail_next_sync(step + 1);
                    }
                    OpenOptions opts;
                    opts.auto_compact_bytes = 0;
                    std::unique_ptr<Store> s;
                    RecoveryReport first;
                    const Status st = Store::open(mem, kDir, opts, s, &first);
                    const std::string what = std::string(d.name) + ", snapshot " + std::to_string(in_snapshot) + ", how " +
                                             std::to_string(how) + ", step " + std::to_string(step) + ", first open: " + st.message();
                    if (how != 0) struck = !st.is_ok();
                    if (st.is_ok() && !(how == 0 && struck)) expect_told(*s, first, what);
                    // Nobody was told by the first: it ended. The second says it all.
                    if (s) CHECK(s->close().is_ok() || !st.is_ok() || how == 0);
                    s.reset();
                    mem.set_step_observer(nullptr);
                    mem.crash(MemFs::CrashPlan{});
                    RecoveryReport second;
                    const Status again = Store::open(mem, kDir, opts, s, &second);
                    if (!again.is_ok()) std::fprintf(stderr, "%s; second: %s\n", what.c_str(), again.message().c_str());
                    CHECK(again.is_ok());
                    expect_told(*s, second, what + ", second");
                    // It is a store as any other: it saves, and holds it.
                    const std::uint64_t before = s->seq();
                    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "after", bytes_of("x")); }).is_ok());
                    CHECK(s->close().is_ok());
                    mem.crash(MemFs::CrashPlan{});
                    CHECK(Store::open(mem, kDir, opts, s).is_ok());
                    CHECK(s->seq() == before + 1 && s->get("made", "after"));
                    ++runs;
                    if (!struck) break;
                    CHECK(step < 200);
                }
            }
        }
    }
    std::printf("  PASS test_no_saved_change_is_lost_silently (%d runs)\n", runs);
}

// What is kept aside is every byte that was cut.
void test_a_retried_open_keeps_one_copy() {
    std::vector<std::uint64_t> ends;
    MemFs mem = four_changes(1, ends);
    mem.corrupt_durable(kDir + "/log", ends[2] + 33, 0x5Au);
    std::unique_ptr<Store> s;
    for (int i = 0; i < 5; ++i) {
        // The log cannot be cut: tried again every few seconds, as core does.
        int seen = 0;
        mem.set_step_observer([&](const char* what, const std::string&) {
            if (std::string(what) == "syncdir" && ++seen == 1) mem.kill();
        });
        CHECK(!Store::open(mem, kDir, OpenOptions{}, s).is_ok());
        mem.set_step_observer(nullptr);
        mem.crash(MemFs::CrashPlan{});
    }
    std::vector<std::string> names;
    CHECK(mem.list(kDir, names).is_ok());
    int logs = 0, notes = 0;
    for (const auto& n : names) {
        if (n.rfind("aside-log-", 0) == 0) ++logs;
        if (n.rfind("aside-note-", 0) == 0) ++notes;
    }
    CHECK(logs == 1 && notes == 1);
    std::printf("  PASS test_a_retried_open_keeps_one_copy\n");
}

// A log that begins past 1 beside no snapshot: a full store would open empty.
void test_a_missing_snapshot_is_refused() {
    std::vector<std::uint64_t> ends;
    MemFs mem = four_changes(2, ends);
    CHECK(mem.remove(kDir + "/snapshot").is_ok());
    CHECK(mem.sync_dir(kDir).is_ok());
    Bytes before, after;
    CHECK(mem.read_whole(kDir + "/log", before).is_ok());
    std::unique_ptr<Store> s;
    const Status st = Store::open(mem, kDir, OpenOptions{}, s);
    CHECK(!st.is_ok() && st.message().find("snapshot") != std::string::npos && st.message().find("missing") != std::string::npos);
    CHECK(mem.read_whole(kDir + "/log", after).is_ok() && after == before);
    std::printf("  PASS test_a_missing_snapshot_is_refused\n");
}

// A directory whose list leaves a file out, or fails half way: the store is no new one.
void test_a_list_that_leaves_the_snapshot_out() {
    class ShortList : public MemFs {
    public:
        explicit ShortList(const MemFs& disk) : MemFs(disk) {}
        bool fails = false;
        Status list(const std::string& dir, std::vector<std::string>& names) override {
            const Status s = MemFs::list(dir, names);
            names.erase(std::remove(names.begin(), names.end(), "snapshot"), names.end());
            return fails ? Status::failed("injected readdir error") : s;
        }
    };
    std::vector<std::uint64_t> ends;
    ShortList mem(four_changes(4, ends));
    std::unique_ptr<Store> s;
    mem.fails = true;
    CHECK(!Store::open(mem, kDir, OpenOptions{}, s).is_ok());
    mem.fails = false;
    CHECK(Store::open(mem, kDir, OpenOptions{}, s).is_ok());
    CHECK(s->seq() == 4 && s->get("made", "1") && s->get("made", "4"));
    CHECK(s->close().is_ok());
    s.reset();
    // It is gone: all four changes were in it, and the log beside it is empty.
    CHECK(mem.remove(kDir + "/snapshot").is_ok());
    CHECK(mem.sync_dir(kDir).is_ok());
    const Status st = Store::open(mem, kDir, OpenOptions{}, s);
    CHECK(!st.is_ok() && st.message().find("missing") != std::string::npos);
    std::printf("  PASS test_a_list_that_leaves_the_snapshot_out\n");
}

} // namespace

int main() {
    test_damaged_batch_is_set_aside_and_open_succeeds();
    test_good_prefix_is_applied_and_the_hole_is_not();
    test_damaged_snapshot_is_refused();
    test_no_saved_change_is_lost_silently();
    test_a_retried_open_keeps_one_copy();
    test_a_missing_snapshot_is_refused();
    test_a_list_that_leaves_the_snapshot_out();
    std::printf("store_aside: ALL PASSED (%d assertions)\n", g_checks);
    return 0;
}
