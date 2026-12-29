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

// The capacity estimate can disagree with actual snapshot writes on the same filesystem.
class EstimateFs final : public MemFs {
    class EstimatedLog final : public AppendFile {
    public:
        EstimatedLog(std::unique_ptr<AppendFile> log, const bool& underestimate)
            : log_(std::move(log)), underestimate_(underestimate) {}
        Status size(std::uint64_t& bytes) const override { return log_->size(bytes); }
        Status append(ByteSpan data) override { return log_->append(data); }
        Status sync() override { return log_->sync(); }
        Status check_disk_headroom(std::uint64_t data, std::uint64_t scratch) const override {
            return underestimate_ ? check_disk_blocks("aside/log", 0, 4096, data, scratch) : Status::ok();
        }

    private:
        std::unique_ptr<AppendFile> log_;
        const bool& underestimate_;
    };

public:
    Status open_append(const std::string& path, std::unique_ptr<AppendFile>& out,
                       std::uint64_t* size_out) override {
        std::unique_ptr<AppendFile> log;
        const Status opened = MemFs::open_append(path, log, size_out);
        if (opened.is_ok()) out = std::make_unique<EstimatedLog>(std::move(log), underestimate);
        return opened;
    }
    Status write_new(const std::string& path, ByteSpan bytes) override {
        if (underestimate && path == "aside/snapshot.tmp") {
            ++recovery_writes;
            if (fail_recovery_write) fail_next_write_half();
        }
        return MemFs::write_new(path, bytes);
    }

    bool underestimate = false;
    bool fail_recovery_write = false;
    unsigned recovery_writes = 0;
};

// A snapshot, then two batches, and the first payload CRC is flipped. The second frame stays whole.
// Open keeps the snapshot and the unapplied bytes, and does not apply the hole.
void check_damaged_batch_recovery(bool real_write_failure) {
    EstimateFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "aside", OpenOptions{}, s).is_ok());
    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "base", bytes_of("zero")); }).is_ok());
    CHECK(s->first_snapshot().is_ok());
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

    Bytes snapshot_before, floor_before;
    CHECK(mem.read_whole("aside/snapshot", snapshot_before).is_ok());
    CHECK(mem.read_whole("aside/log.floor", floor_before).is_ok());
    mem.underestimate = true;
    if (real_write_failure) {
        mem.fail_recovery_write = true;
        const auto failed = Store::open(mem, "aside", OpenOptions{}, s);
        CHECK(failed.code() == Status::Code::Failed);
        CHECK(!s && mem.recovery_writes == 1);
        Bytes unchanged;
        CHECK(mem.read_whole("aside/snapshot", unchanged).is_ok() && unchanged == snapshot_before);
        CHECK(mem.read_whole("aside/log", unchanged).is_ok() && unchanged == damaged);
        CHECK(mem.read_whole("aside/log.floor", unchanged).is_ok() && unchanged == floor_before);
        CHECK(mem.read_whole("aside/snapshot.tmp", unchanged).code() == Status::Code::NotFound);
        CHECK(mem.read_whole("aside/aside-log-0", unchanged).is_ok() && unchanged == damaged);
        mem.clean_reboot();
        mem.fail_recovery_write = false;
    }

    RecoveryReport rep;
    Status st = Store::open(mem, "aside", OpenOptions{}, s, &rep);
    if (!st.is_ok()) {
        std::fprintf(stderr, "open failed: %s\n", st.message().c_str());
    }
    CHECK(st.is_ok());
    CHECK(mem.recovery_writes == (real_write_failure ? 2u : 1u));
    CHECK(s != nullptr);
    CHECK(s->get("made", "base").has_value());
    CHECK(!s->get("made", "alpha").has_value());
    CHECK(!s->get("made", "beta").has_value());
    CHECK(rep.replayed_batches == 0);
    CHECK(s->seq() == 4);
    expect_log_notice(rep, "aside/aside-log-0", damaged.size(), "seq 2 to seq 3");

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
}

void test_damaged_batch_is_set_aside_and_open_succeeds() {
    check_damaged_batch_recovery(false);
    check_damaged_batch_recovery(true);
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
    CHECK(live.empty() && s->seq() == 4);      // what is left of it is in the snapshot, past every lost number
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
    bool first = false;     // the log's first change is hit: with no snapshot nothing comes before it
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

// Every saved change is there, or the notice names it; and none that follows a missing one is applied. Whoever has seen a
// lost one can tell: no number is given again, and what is asked for past it is refused.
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
    if (missing == 0) return;
    CHECK(s.seq() > 4);
    std::vector<WatchEvent> since;
    for (int seen = missing; seen <= 4; ++seen) CHECK(!s.poll_watches(static_cast<std::uint64_t>(seen), since).is_ok());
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
            const bool first = at == 0;
            damages.push_back({"a header", [at](MemFs& m) { m.corrupt_durable(kDir + "/log", at + 9, 0x5Au); }, first});
            damages.push_back({"a magic", [at](MemFs& m) { m.corrupt_durable(kDir + "/log", at + 3, 0x01u); }, first});
            damages.push_back({"a payload", [at](MemFs& m) { m.corrupt_durable(kDir + "/log", at + 33, 0x5Au); }, first});
            damages.push_back({"cut inside", [at](MemFs& m) { CHECK(m.truncate_and_sync(kDir + "/log", at + 40).is_ok()); }, first});
            damages.push_back({"cut in a header", [at](MemFs& m) { CHECK(m.truncate_and_sync(kDir + "/log", at + 9).is_ok()); }, first});
            damages.push_back({"cut before", [at](MemFs& m) { CHECK(m.truncate_and_sync(kDir + "/log", at).is_ok()); }, first});
        }
        damages.push_back({"all zero", [&](MemFs& m) {
            CHECK(m.write_new(kDir + "/log", Bytes(static_cast<std::size_t>(ends[4]), 0)).is_ok());
            CHECK(m.sync_dir(kDir).is_ok());
        }, true});
        damages.push_back({"the floor", [](MemFs& m) { m.corrupt_durable(kDir + "/log.floor", 5, 0x5Au); }, false});
        if (in_snapshot != 0) {
            // All that is left is the snapshot: its number counts too.
            damages.push_back({"the floor and all of the log", [](MemFs& m) {
                m.corrupt_durable(kDir + "/log.floor", 5, 0x5Au);
                CHECK(m.truncate_and_sync(kDir + "/log", 0).is_ok());
            }, false});
        }
        damages.push_back({"the floor and the end", [&](MemFs& m) {
            m.corrupt_durable(kDir + "/log.floor", 5, 0x5Au);
            m.corrupt_durable(kDir + "/log", ends[4] - 1, 0x5Au);
        }, false});
        for (const Damage& d : damages) {
            for (const int how : {0, 1, 2}) {
                for (int step = 0;; ++step) {
                    MemFs mem = whole;
                    d.strike(mem);
                    int n = 0;
                    bool struck = false;
                    mem.set_step_observer([&](const char*, const std::string&) {
                        if (n++ != step) return;
                        struck = true;
                        if (how == 0) mem.kill();
                        else if (how == 1) mem.fail_next_write();
                        else mem.fail_next_sync();
                    });
                    OpenOptions opts;
                    opts.auto_compact_bytes = 0;
                    std::unique_ptr<Store> s;
                    RecoveryReport first;
                    const Status st = Store::open(mem, kDir, opts, s, &first);
                    const std::string what = std::string(d.name) + ", snapshot " + std::to_string(in_snapshot) + ", how " +
                                             std::to_string(how) + ", step " + std::to_string(step) + ", first open: " + st.message();
                    if (st.is_ok() && !(how == 0 && struck)) expect_told(*s, first, what);
                    // Nobody was told by the first: it ended. The second says it all.
                    if (s) CHECK(s->close().is_ok() || !st.is_ok() || how == 0);
                    s.reset();
                    mem.set_step_observer(nullptr);
                    mem.clear_faults();
                    mem.crash(MemFs::CrashPlan{});
                    RecoveryReport second;
                    const Status again = Store::open(mem, kDir, opts, s, &second);
                    if (!again.is_ok()) std::fprintf(stderr, "%s; second: %s\n", what.c_str(), again.message().c_str());
                    if (d.first && in_snapshot == 0) {
                        // Never an empty store of a full one: refused, and every byte is as it was.
                        CHECK(!st.is_ok() && !again.is_ok());
                        CHECK(again.message().find("nothing was changed") != std::string::npos);
                        MemFs hurt = whole;
                        d.strike(hurt);
                        for (const char* file : {"/log", "/log.floor"}) {
                            Bytes was, is;
                            CHECK(hurt.read_whole(kDir + file, was).is_ok() && mem.read_whole(kDir + file, is).is_ok());
                            CHECK(was == is);
                        }
                        ++runs;
                        if (!struck) break;
                        continue;
                    }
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

// A full disk: the copy does not fit. What was written of it is given back, however often it is tried, and nothing is cut.
void test_a_full_disk_keeps_no_half_copy() {
    std::vector<std::uint64_t> ends;
    MemFs mem = four_changes(1, ends);
    mem.corrupt_durable(kDir + "/log", ends[2] + 33, 0x5Au);
    Bytes was, is;
    CHECK(mem.read_whole(kDir + "/log", was).is_ok());
    std::unique_ptr<Store> s;
    std::vector<std::string> names;
    for (int i = 0; i < 5; ++i) {
        mem.fail_next_write_half();
        CHECK(!Store::open(mem, kDir, OpenOptions{}, s).is_ok());
        CHECK(mem.list(kDir, names).is_ok());
        for (const auto& n : names) CHECK(n.rfind("aside", 0) != 0);
        CHECK(mem.read_whole(kDir + "/log", is).is_ok() && is == was);
    }
    RecoveryReport rep;
    CHECK(Store::open(mem, kDir, OpenOptions{}, s, &rep).is_ok());
    expect_told(*s, rep, "after a full disk");
    std::printf("  PASS test_a_full_disk_keeps_no_half_copy\n");
}

// What a later build wrote is not damage: refused, said to be the build's, and nothing is written.
void test_a_newer_builds_files_are_refused() {
    std::vector<std::uint64_t> ends;
    const MemFs whole = four_changes(1, ends);
    const auto sum = [](Bytes& b, std::size_t from, std::size_t n) { put_u32(b.data() + from + n, crc32c(ByteSpan(b.data() + from, n))); };
    const std::size_t third = static_cast<std::size_t>(ends[2]), last = static_cast<std::size_t>(ends[3]);
    const std::vector<std::pair<const char*, std::function<void(MemFs&)>>> newer = {
        {"a batch of a later format", [&](MemFs& m) {
            Bytes log;
            CHECK(m.read_whole(kDir + "/log", log).is_ok());
            put_u16(log.data() + last + 4, Journal::kFormatMajor + 1);
            sum(log, last, 28);
            CHECK(m.write_new(kDir + "/log", log).is_ok());
        }},
        {"another magic", [&](MemFs& m) {
            Bytes log;
            CHECK(m.read_whole(kDir + "/log", log).is_ok());
            log[third + 3] = '3';
            log[third + 21] ^= 0x7F;
            CHECK(m.write_new(kDir + "/log", log).is_ok());
        }},
        {"one that needs a later reader, behind damage", [&](MemFs& m) {
            Bytes log;
            CHECK(m.read_whole(kDir + "/log", log).is_ok());
            put_u16(log.data() + last + 6, 99);
            sum(log, last, 28);
            log[third + 33] ^= 0x5A;
            CHECK(m.write_new(kDir + "/log", log).is_ok());
        }},
        {"another floor", [&](MemFs& m) {
            const std::string text = "JLF2 and whatever a later build keeps";
            CHECK(m.write_new(kDir + "/log.floor", bytes_of(text)).is_ok());
        }},
    };
    for (const auto& [what, strike] : newer) {
        MemFs mem = whole;
        strike(mem);
        CHECK(mem.sync_dir(kDir).is_ok());
        std::vector<std::string> before, after;
        Bytes was, is;
        CHECK(mem.list(kDir, before).is_ok() && mem.read_whole(kDir + "/log", was).is_ok());
        std::unique_ptr<Store> s;
        RecoveryReport rep;
        const Status st = Store::open(mem, kDir, OpenOptions{}, s, &rep);
        if (st.is_ok() || !rep.build_cannot_read) std::fprintf(stderr, "%s: %s\n", what, st.message().c_str());
        CHECK(st.code() == Status::Code::Refused && rep.build_cannot_read);
        CHECK(st.message().find("newer build") != std::string::npos);
        CHECK(mem.list(kDir, after).is_ok() && mem.read_whole(kDir + "/log", is).is_ok());
        CHECK(before == after && was == is);
    }
    std::printf("  PASS test_a_newer_builds_files_are_refused\n");
}

// A log put back from a copy, over one that was written on after it: what came after is gone, and that is said.
void test_a_log_put_back_by_hand_is_told() {
    std::vector<std::uint64_t> ends;
    MemFs mem = four_changes(1, ends);
    Bytes copy;
    CHECK(mem.read_whole(kDir + "/log", copy).is_ok());
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, kDir, OpenOptions{}, s).is_ok());
    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "5", bytes_of("change")); }).is_ok());
    CHECK(s->close().is_ok());
    s.reset();
    CHECK(mem.write_new(kDir + "/log", copy).is_ok());
    CHECK(mem.sync_dir(kDir).is_ok());
    RecoveryReport rep;
    CHECK(Store::open(mem, kDir, OpenOptions{}, s, &rep).is_ok());
    CHECK(rep.notice.find("saved changes seq 5 could not") != std::string::npos);
    CHECK(s->seq() == 6 && s->get("made", "4") && !s->get("made", "5"));
    std::printf("  PASS test_a_log_put_back_by_hand_is_told\n");
}

// The power went between a snapshot and the emptying of the log. The next open empties it, so damage to a change that the
// snapshot has costs nothing that was saved after.
void test_a_log_the_snapshot_has_is_emptied() {
    std::vector<std::uint64_t> ends;
    MemFs mem = four_changes(0, ends);
    std::unique_ptr<Store> s;
    OpenOptions opts;
    opts.auto_compact_bytes = 0;
    CHECK(Store::open(mem, kDir, opts, s).is_ok());
    int renames = 0;
    mem.set_step_observer([&](const char* what, const std::string&) {
        if (std::string(what) == "syncdir" && ++renames == 1) mem.kill();
    });
    CHECK(!s->compact().is_ok());
    s.reset();
    mem.set_step_observer(nullptr);
    mem.crash(MemFs::CrashPlan{});
    CHECK(mem.durable_size(kDir + "/log") == ends[4]);
    RecoveryReport rep;
    CHECK(Store::open(mem, kDir, opts, s, &rep).is_ok());
    CHECK(rep.notice.empty() && s->seq() == 4 && s->get("made", "1") && s->get("made", "4"));
    CHECK(mem.durable_size(kDir + "/log") == 0);
    CHECK(s->transact([](Transaction& tx) { return tx.put("made", "5", bytes_of("change")); }).is_ok());
    CHECK(s->close().is_ok());
    std::printf("  PASS test_a_log_the_snapshot_has_is_emptied\n");
}

// The program was killed with the new snapshot in its place and its name not yet on the disk. The next open sees the name, for
// that is the running system's; then the power goes, at each step of that open in turn, and takes the name with it. Whatever
// the open had done by then, the four changes are there after it.
void test_a_snapshot_that_is_only_seen_empties_no_log() {
    std::vector<std::uint64_t> ends;
    MemFs seen = four_changes(0, ends);
    {
        std::unique_ptr<Store> s;
        OpenOptions opts;
        opts.auto_compact_bytes = 0;
        CHECK(Store::open(seen, kDir, opts, s).is_ok());
        seen.set_fail([](const char* what, const std::string&) { return std::string(what) == "syncdir"; });
        CHECK(!s->compact().is_ok());
        s.reset();
        seen.set_fail({});
    }
    std::vector<std::string> names;
    CHECK(seen.list(kDir, names).is_ok());
    CHECK(std::find(names.begin(), names.end(), "snapshot") != names.end() && seen.pending_dir_op_count() != 0);
    bool whole = false;
    int step = 1;
    for (; !whole && step < 100; ++step) {
        MemFs mem = seen;
        int at = 0;
        mem.set_step_observer([&](const char*, const std::string&) {
            if (++at == step) mem.kill();
        });
        std::unique_ptr<Store> s;
        whole = Store::open(mem, kDir, OpenOptions{}, s).is_ok() && at < step;
        s.reset();
        mem.set_step_observer(nullptr);
        mem.crash(MemFs::CrashPlan{});
        RecoveryReport rep;
        const Status st = Store::open(mem, kDir, OpenOptions{}, s, &rep);
        if (!st.is_ok()) std::fprintf(stderr, "the power went at step %d of the open: %s\n", step, st.message().c_str());
        CHECK(st.is_ok() && rep.notice.empty());
        for (int i = 1; i <= 4; ++i) CHECK(s->get("made", std::to_string(i)));
    }
    CHECK(whole && step > 5);
    std::printf("  PASS test_a_snapshot_that_is_only_seen_empties_no_log\n");
}

// A snapshot whose sum is right and whose content this build cannot read: the open is refused, and the log beside it, which
// has the same changes, is as it was.
void test_a_snapshot_that_cannot_be_read_empties_no_log() {
    std::vector<std::uint64_t> ends;
    MemFs mem = four_changes(4, ends);
    Bytes log, after;
    {
        MemFs before = four_changes(0, ends);
        CHECK(before.read_whole(kDir + "/log", log).is_ok() && log.size() == ends[4]);
    }
    // As the power left it: the snapshot has all four, and so has the log.
    CHECK(mem.write_new(kDir + "/log", log).is_ok() && mem.sync_dir(kDir).is_ok());
    OpenOptions other;
    other.manifest.strict_kinds = true;       // a build that knows no kind "made"
    std::unique_ptr<Store> s;
    CHECK(!Store::open(mem, kDir, other, s).is_ok());
    CHECK(mem.read_whole(kDir + "/log", after).is_ok() && after == log);
    CHECK(Store::open(mem, kDir, OpenOptions{}, s).is_ok());
    CHECK(s->get("made", "4") && mem.durable_size(kDir + "/log") == 0);
    std::printf("  PASS test_a_snapshot_that_cannot_be_read_empties_no_log\n");
}

// The steps a test has fail, by name: "syncdir", "rename /log", "write log.new". The first word is the step, the second, when
// there is one, the end of the path it is on.
void fail(MemFs& mem, std::vector<std::string> steps) {
    mem.set_fail([steps = std::move(steps)](const char* what, const std::string& path) {
        return std::any_of(steps.begin(), steps.end(), [&](const std::string& step) {
            const auto space = step.find(' ');
            if (step.substr(0, space) != what) return false;
            const std::string end = space == std::string::npos ? "" : step.substr(space + 1);
            return path.size() >= end.size() && path.compare(path.size() - end.size(), end.size(), end) == 0;
        });
    });
}

// How many batches the log holds, and that none of them is in the snapshot: what an open store may have in front of the next save.
std::size_t behind_the_snapshot(MemFs& mem) {
    Bytes log, snap;
    CHECK(mem.read_whole(kDir + "/log", log).is_ok());
    const std::uint64_t has = mem.read_whole(kDir + "/snapshot", snap).is_ok() ? get_u64(snap.data() + 8) : 0;
    std::size_t n = 0;
    for (std::size_t at = 0; at < log.size(); ++n) {
        CHECK(whole_batch_at(log, at) && get_u64(log.data() + at + 8) == has + n + 1);
        at += Journal::kBatchHeaderBytes + get_u32(log.data() + at + 20);
    }
    return n;
}

Status save(Store& s, const std::string& key) {
    return s.transact([&](Transaction& tx) { return tx.put("made", key, bytes_of("change")); });
}

void expect_changes(MemFs& mem, int last) {
    std::unique_ptr<Store> s;
    RecoveryReport rep;
    const Status st = Store::open(mem, kDir, OpenOptions{}, s, &rep);
    if (!st.is_ok()) std::fprintf(stderr, "%s\n", st.message().c_str());
    CHECK(st.is_ok() && rep.notice.empty());
    for (int i = 1; i <= last; ++i) CHECK(s->get("made", std::to_string(i)));
    (void)behind_the_snapshot(mem);
}

// A rename can report an error even though the new snapshot took its name.
// No later batch may be appended behind the log that snapshot already covers.
void test_an_ambiguous_snapshot_rename_stops_writes() {
    struct RenameFs : MemFs {
        Status rename(const std::string& from, const std::string& to) override {
            Status result = MemFs::rename(from, to);
            if (result.is_ok() && to == kDir + "/snapshot") {
                renamed = true;
                return Status::failed("snapshot rename result unknown");
            }
            return result;
        }
        bool renamed = false;
    } mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, kDir, OpenOptions{}, s).is_ok());
    CHECK(save(*s, "1").is_ok());
    CHECK(!s->compact().is_ok() && mem.renamed);
    CHECK(s->failed());
    CHECK(!save(*s, "2").is_ok());
    s.reset();
    MemFs named = mem;
    expect_changes(named, 1);
    mem.crash(MemFs::CrashPlan{});
    expect_changes(mem, 1);
}

// The snapshot has its place, and the log cannot be emptied after it. Whatever cannot be done, no change is ever saved behind
// those the snapshot has: the log is cut in its own file, or the store saves nothing more until it is opened again.
void test_a_snapshot_whose_log_stays_saves_nothing_more() {
    const std::vector<std::pair<std::vector<std::string>, bool>> cases = {
        {{"write log.new"}, true},                  // no room, or no file to be had: cut in its own file
        {{"rename /log"}, true},
        {{"write log.new", "truncate log"}, false},
        {{"rename /log", "truncate log"}, false},
        {{"syncdir"}, false},                       // the snapshot may be the old one or the new one on the disk
    };
    for (const auto& [steps, goes_on] : cases) {
        std::vector<std::uint64_t> ends;
        MemFs mem = four_changes(0, ends);
        std::unique_ptr<Store> s;
        OpenOptions opts;
        opts.auto_compact_bytes = 0;
        CHECK(Store::open(mem, kDir, opts, s).is_ok());
        fail(mem, steps);
        const Status st = s->compact();
        if (st.is_ok() != goes_on) std::fprintf(stderr, "%s: %s\n", steps.back().c_str(), st.message().c_str());
        CHECK(st.is_ok() == goes_on);
        mem.set_fail({});
        CHECK(save(*s, "5").is_ok() == goes_on);
        if (goes_on) CHECK(behind_the_snapshot(mem) == 1);
        s.reset();
        MemFs killed = mem;
        expect_changes(killed, goes_on ? 5 : 4);
        mem.crash(MemFs::CrashPlan{});
        expect_changes(mem, goes_on ? 5 : 4);
    }
    std::printf("  PASS test_a_snapshot_whose_log_stays_saves_nothing_more\n");
}

// The same at an open that finds such a log, with a torn end behind it or none: emptied one way or the other, or the open is
// refused with the log as it was.
void test_an_open_that_cannot_empty_the_log() {
    const std::vector<std::pair<std::vector<std::string>, bool>> cases = {
        {{"write log.new"}, true},
        {{"rename /log"}, true},
        {{"write log.new", "truncate log"}, false},
        {{"rename /log", "truncate log"}, false},
    };
    for (const auto& [steps, opens] : cases) {
        for (const bool torn : {false, true}) {
            std::vector<std::uint64_t> ends;
            Bytes log, is;
            CHECK(four_changes(0, ends).read_whole(kDir + "/log", log).is_ok());
            if (torn) log.insert(log.end(), 20, 0x5A);
            MemFs mem = four_changes(4, ends);
            CHECK(mem.write_new(kDir + "/log", log).is_ok() && mem.sync_dir(kDir).is_ok());
            fail(mem, steps);
            std::unique_ptr<Store> s;
            CHECK(Store::open(mem, kDir, OpenOptions{}, s).is_ok() == opens);
            mem.set_fail({});
            if (opens) {
                CHECK(save(*s, "5").is_ok() && behind_the_snapshot(mem) == 1);
            } else {
                CHECK(mem.read_whole(kDir + "/log", is).is_ok() && is == log);
            }
            s.reset();
            mem.crash(MemFs::CrashPlan{});
            expect_changes(mem, opens ? 5 : 4);
        }
    }
    std::printf("  PASS test_an_open_that_cannot_empty_the_log\n");
}

// Nothing of the log is cut before the snapshot has been read, damaged log or torn. And once it is read, what the snapshot has
// does not stay in front of the next save.
void test_a_damaged_log_is_cut_after_the_snapshot_is_read() {
    for (const bool torn : {false, true}) {
        std::vector<std::uint64_t> ends;
        Bytes log, is;
        CHECK(four_changes(0, ends).read_whole(kDir + "/log", log).is_ok());
        if (torn) log.resize(log.size() - 3);
        else log[static_cast<std::size_t>(ends[1]) + 33] ^= 0x5A;       // the second of four, all in the snapshot
        MemFs mem = four_changes(4, ends);
        CHECK(mem.write_new(kDir + "/log", log).is_ok() && mem.sync_dir(kDir).is_ok());
        OpenOptions other;
        other.manifest.strict_kinds = true;
        std::unique_ptr<Store> s;
        CHECK(!Store::open(mem, kDir, other, s).is_ok());
        CHECK(mem.read_whole(kDir + "/log", is).is_ok() && is == log);
        CHECK(Store::open(mem, kDir, OpenOptions{}, s).is_ok());
        CHECK(behind_the_snapshot(mem) == 0);
        CHECK(save(*s, std::to_string(s->seq() + 1)).is_ok() && behind_the_snapshot(mem) == 1);
        for (int i = 1; i <= 4; ++i) CHECK(s->get("made", std::to_string(i)));
    }
    std::printf("  PASS test_a_damaged_log_is_cut_after_the_snapshot_is_read\n");
}

// With an unreadable floor, a snapshot and an apparently older log cannot
// distinguish a covered log from one that used to contain a fifth change.
enum class MissingFifth { ArchivedLog, BrokenHeader, LostTail };
void check_missing_fifth(MissingFifth damage) {
    std::vector<std::uint64_t> ends;
    MemFs old = four_changes(0, ends);
    MemFs compacted = four_changes(4, ends);
    const bool archived = damage == MissingFifth::ArchivedLog;
    MemFs mem = archived ? compacted : old;
    Bytes backup, log;
    CHECK(old.read_whole(kDir + "/log", backup).is_ok());
    std::unique_ptr<Store> s;
    OpenOptions opts;
    opts.auto_compact_bytes = 0;
    CHECK(Store::open(mem, kDir, opts, s).is_ok());
    // A person can save a copy of an old log as an ordinary attachment.
    if (archived) {
        CHECK(s->transact([&](Transaction& tx) { return tx.put("made", "5", backup); }).is_ok());
    } else {
        CHECK(save(*s, "5").is_ok());
    }
    CHECK(s->seq() == 5 && s->close().is_ok());
    s.reset();

    if (!archived) {
        // Earlier builds could append behind the batches covered by snapshot 4.
        Bytes snapshot;
        CHECK(compacted.read_whole(kDir + "/snapshot", snapshot).is_ok());
        CHECK(mem.write_new(kDir + "/snapshot", snapshot).is_ok() && mem.sync_dir(kDir).is_ok());
    }
    const std::size_t fifth = archived ? 0 : backup.size();
    CHECK(mem.read_whole(kDir + "/log", log).is_ok());
    CHECK(whole_batch_at(log, fifth) && get_u64(log.data() + fifth + 8) == 5);
    if (damage == MissingFifth::LostTail) {
        CHECK(mem.truncate_and_sync(kDir + "/log", fifth).is_ok());
    } else {
        mem.corrupt_durable(kDir + "/log", fifth + 28, 0x5Au);
    }
    mem.corrupt_durable(kDir + "/log.floor", 20, 0x5Au);
    CHECK(mem.read_whole(kDir + "/log", log).is_ok() && !whole_batch_at(log, fifth));
    RecoveryReport rep;
    CHECK(Store::open(mem, kDir, opts, s, &rep).is_ok());
    for (int i = 1; i <= 4; ++i) CHECK(s->get("made", std::to_string(i)));
    CHECK(!s->get("made", "5"));
    CHECK(rep.notice.find("may be missing") != std::string::npos);
    if (damage != MissingFifth::LostTail) {
        Bytes aside;
        CHECK(mem.read_whole(kDir + "/aside-log-" + std::to_string(fifth), aside).is_ok());
        CHECK(aside == Bytes(log.begin() + static_cast<Bytes::difference_type>(fifth), log.end()));
    }
    CHECK(save(*s, "6").is_ok() && s->seq() > 5);
}

// A floor that cannot be read is written anew behind the snapshot. The power goes at each step of that open, with every choice
// of the names that had reached the disk: the four changes are there, and never is the log empty beside the floor that cannot be
// read, which would be a damage found again with nothing left to look at.
void test_a_floor_written_anew_is_on_the_disk_before_the_log_goes() {
    std::vector<std::uint64_t> ends;
    MemFs hurt = four_changes(1, ends);
    hurt.corrupt_durable(kDir + "/log.floor", 6);
    Bytes original;
    CHECK(hurt.read_whole(kDir + "/log", original).is_ok());
    bool whole = false;
    for (int step = 1; !whole && step < 200; ++step) {
        for (unsigned names = 0; names < 16; ++names) {
            MemFs mem = hurt;
            int at = 0;
            mem.set_step_observer([&](const char*, const std::string&) {
                if (++at == step) mem.kill();
            });
            std::unique_ptr<Store> s;
            whole = Store::open(mem, kDir, OpenOptions{}, s).is_ok() && at < step;
            s.reset();
            mem.set_step_observer(nullptr);
            if (names >> std::min<std::size_t>(mem.pending_dir_op_count(), 4) != 0) continue;
            MemFs::CrashPlan plan;
            for (std::size_t i = 0; i < mem.pending_dir_op_count(); ++i) plan.keep_dir_ops.push_back((names >> i & 1u) != 0);
            mem.crash(plan);
            Bytes log, floor;
            CHECK(mem.read_whole(kDir + "/log", log).is_ok() && mem.read_whole(kDir + "/log.floor", floor).is_ok());
            const bool reads = floor.size() == 24 && crc32c(ByteSpan(floor.data(), 20)) == get_u32(floor.data() + 20);
            if (log.empty() && !reads) std::fprintf(stderr, "step %d, names %u: an empty log beside the bad floor\n", step, names);
            CHECK(!log.empty() || reads);
            // Several cuts (starting at step 16) can publish the recovery
            // snapshot before its replacement floor. Only in that state can
            // reopening repeat the warning to avoid hiding a missing tail.
            Bytes snapshot;
            CHECK(mem.read_whole(kDir + "/snapshot", snapshot).is_ok() && snapshot.size() >= 16);
            const bool interrupted = !reads && log == original && get_u64(snapshot.data() + 8) > 4;
            CHECK(Store::open(mem, kDir, OpenOptions{}, s).is_ok());
            for (int i = 1; i <= 4; ++i) CHECK(s->get("made", std::to_string(i)));
            std::vector<std::string> files;
            CHECK(mem.list(kDir, files).is_ok());
            const auto notes = std::count_if(files.begin(), files.end(), [](const std::string& n) { return n.rfind("aside-note-", 0) == 0; });
            const bool repeated = interrupted && notes == 2;
            if (repeated) std::printf("Repeated warning at %d names %u\n", step, names);
            if (notes != 1 && !repeated) std::fprintf(stderr, "step %d, names %u: %d notes of one damage\n", step, names, static_cast<int>(notes));
            CHECK(notes == 1 || repeated);
            // And the next open finds nothing at all.
            s.reset();
            CHECK(Store::open(mem, kDir, OpenOptions{}, s).is_ok());
            std::vector<std::string> later;
            CHECK(mem.list(kDir, later).is_ok() && later == files);
        }
    }
    CHECK(whole);
    std::printf("  PASS test_a_floor_written_anew_is_on_the_disk_before_the_log_goes\n");
}

// Nothing in the log can be read, and the floor is not there either. It is no refusal, for a first write cut short looks the
// same; it is kept and told.
void test_a_missing_floor_is_told() {
    std::vector<std::uint64_t> ends;
    MemFs mem = four_changes(0, ends);
    CHECK(mem.remove(kDir + "/log.floor").is_ok());
    CHECK(mem.sync_dir(kDir).is_ok());
    CHECK(mem.truncate_and_sync(kDir + "/log", ends[1]).is_ok());
    mem.corrupt_durable(kDir + "/log", 9, 0x5Au);
    Bytes was, kept;
    CHECK(mem.read_whole(kDir + "/log", was).is_ok());
    std::unique_ptr<Store> s;
    RecoveryReport rep;
    CHECK(Store::open(mem, kDir, OpenOptions{}, s, &rep).is_ok());
    CHECK(rep.notice.find("nothing in the log can be read") != std::string::npos);
    CHECK(mem.read_whole(kDir + "/aside-log-0", kept).is_ok() && kept == was);
    CHECK(s->seq() > 4 && !s->get("made", "1"));
    std::printf("  PASS test_a_missing_floor_is_told\n");
}

// The snapshot and the floor are gone, and the one change left in the log is torn: its header tells that it was the fifth. The
// store was never new, so it is refused and nothing is changed.
void test_a_later_change_alone_is_no_new_store() {
    std::vector<std::uint64_t> ends;
    MemFs mem = four_changes(4, ends);
    {
        std::unique_ptr<Store> s;
        CHECK(Store::open(mem, kDir, OpenOptions{}, s).is_ok());
        CHECK(s->transact([](Transaction& tx) { return tx.put("made", "5", bytes_of("change")); }).is_ok());
        CHECK(s->close().is_ok());
    }
    CHECK(mem.remove(kDir + "/log.floor").is_ok() && mem.remove(kDir + "/snapshot").is_ok() && mem.sync_dir(kDir).is_ok());
    CHECK(mem.truncate_and_sync(kDir + "/log", mem.durable_size(kDir + "/log") - 3).is_ok());
    Bytes was, is;
    CHECK(mem.read_whole(kDir + "/log", was).is_ok());
    std::unique_ptr<Store> s;
    const Status st = Store::open(mem, kDir, OpenOptions{}, s);
    CHECK(!st.is_ok() && st.message().find("nothing was changed") != std::string::npos);
    CHECK(mem.read_whole(kDir + "/log", is).is_ok() && is == was);
    std::printf("  PASS test_a_later_change_alone_is_no_new_store\n");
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
    CHECK(!st.is_ok() && st.message().find("nothing was changed") != std::string::npos);
    CHECK(st.message().find("restore the store directory " + kDir + " from a backup, or move it away") != std::string::npos);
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
    CHECK(!st.is_ok() && st.message().find("nothing was changed") != std::string::npos);
    std::printf("  PASS test_a_list_that_leaves_the_snapshot_out\n");
}

} // namespace

// One name, or none for all of them.
int main(int argc, char** argv) {
    int ran = 0;
    const auto run = [&](const char* name, void (*test)()) {
        if (argc > 1 && std::string(argv[1]) != name) return;
        test();
        ++ran;
    };
    run("test_damaged_batch_is_set_aside_and_open_succeeds", test_damaged_batch_is_set_aside_and_open_succeeds);
    run("test_good_prefix_is_applied_and_the_hole_is_not", test_good_prefix_is_applied_and_the_hole_is_not);
    run("test_damaged_snapshot_is_refused", test_damaged_snapshot_is_refused);
    run("test_no_saved_change_is_lost_silently", test_no_saved_change_is_lost_silently);
    run("test_a_retried_open_keeps_one_copy", test_a_retried_open_keeps_one_copy);
    run("test_a_full_disk_keeps_no_half_copy", test_a_full_disk_keeps_no_half_copy);
    run("test_a_newer_builds_files_are_refused", test_a_newer_builds_files_are_refused);
    run("test_a_log_put_back_by_hand_is_told", test_a_log_put_back_by_hand_is_told);
    run("test_a_log_the_snapshot_has_is_emptied", test_a_log_the_snapshot_has_is_emptied);
    run("test_a_snapshot_that_is_only_seen_empties_no_log", test_a_snapshot_that_is_only_seen_empties_no_log);
    run("test_a_snapshot_that_cannot_be_read_empties_no_log", test_a_snapshot_that_cannot_be_read_empties_no_log);
    run("test_an_ambiguous_snapshot_rename_stops_writes", test_an_ambiguous_snapshot_rename_stops_writes);
    run("test_a_snapshot_whose_log_stays_saves_nothing_more", test_a_snapshot_whose_log_stays_saves_nothing_more);
    run("test_an_open_that_cannot_empty_the_log", test_an_open_that_cannot_empty_the_log);
    run("test_a_damaged_log_is_cut_after_the_snapshot_is_read", test_a_damaged_log_is_cut_after_the_snapshot_is_read);
    run("test_archived_log_in_damaged_batch", [] { check_missing_fifth(MissingFifth::ArchivedLog); });
    run("test_damaged_header_after_covered_prefix", [] { check_missing_fifth(MissingFifth::BrokenHeader); });
    run("test_whole_tail_missing_after_covered_prefix", [] { check_missing_fifth(MissingFifth::LostTail); });
    run("test_a_floor_written_anew_is_on_the_disk_before_the_log_goes", test_a_floor_written_anew_is_on_the_disk_before_the_log_goes);
    run("test_a_missing_floor_is_told", test_a_missing_floor_is_told);
    run("test_a_later_change_alone_is_no_new_store", test_a_later_change_alone_is_no_new_store);
    run("test_a_missing_snapshot_is_refused", test_a_missing_snapshot_is_refused);
    run("test_a_list_that_leaves_the_snapshot_out", test_a_list_that_leaves_the_snapshot_out);
    if (ran == 0) return 2;
    std::printf("store_aside: ALL PASSED (%d assertions)\n", g_checks);
    return 0;
}
