// Store compaction off the owner's thread (app/store/compaction.cpp; roadmap row 3.6, t-sp-loop).
//   --unit        MemFs only: no real time, no threads, no files.
//   --functional  the real filesystem in this test's working directory, and a real worker thread.
#include "store.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <future>
#include <string>
#include <vector>

namespace {

using namespace nexus::app::store;

int g_checks = 0;

void fail_at(const char* expr, int line) {
    std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
    std::abort();
}

#define CHECK(expr)                \
    do {                           \
        ++g_checks;                \
        if (!(expr)) {             \
            fail_at(#expr, __LINE__); \
        }                          \
    } while (false)

Bytes bytes_of(const std::string& s) { return Bytes(s.begin(), s.end()); }

bool has_file(Fs& fs, const std::string& dir, const char* name) {
    std::vector<std::string> names;
    if (!fs.list(dir, names).is_ok()) return false;
    for (const auto& n : names) {
        if (n == name) return true;
    }
    return false;
}

// The batch seqs in the log, read from its frame headers.
std::vector<std::uint64_t> log_seqs(Fs& fs, const std::string& dir) {
    std::vector<std::uint64_t> out;
    Bytes log;
    if (!fs.read_whole(dir + "/log", log).is_ok()) return out;
    std::size_t pos = 0;
    while (log.size() - pos >= Journal::kBatchHeaderBytes) {
        out.push_back(get_u64(log.data() + pos + 8));
        pos += Journal::kBatchHeaderBytes + get_u32(log.data() + pos + 20);
    }
    return out;
}

std::uint64_t snapshot_seq(Fs& fs, const std::string& dir) {
    Bytes snap;
    if (!fs.read_whole(dir + "/snapshot", snap).is_ok() || snap.size() < Journal::kSnapshotHeaderBytes) return 0;
    return get_u64(snap.data() + 8);
}

std::uint64_t floor_seq(Fs& fs, const std::string& dir) {
    Bytes floor;
    if (!fs.read_whole(dir + "/log.floor", floor).is_ok() || floor.size() < 12) return 0;
    return get_u64(floor.data() + 4);
}

// Everything a reader can see: records of both kinds, all retained history, and the sequence counters.
std::string dump(const Store& s) {
    std::string out = "seq " + std::to_string(s.seq()) + " floor " + std::to_string(s.history_floor_seq()) +
                      " next " + std::to_string(s.next_history_seq()) + "\n";
    for (const char* kind : {"k", "j"}) {
        for (const auto& r : s.list(kind)) {
            out += "rec " + r.kind + "/" + r.key + " v" + std::to_string(r.version) + " s" +
                   std::to_string(r.schema.major) + "." + std::to_string(r.schema.minor) + " =" +
                   std::string(r.value.begin(), r.value.end()) + "\n";
        }
    }
    for (const auto& h : s.history({}, {}, 0, 1000000)) {
        out += "hist " + std::to_string(h.history_seq) + " tx" + std::to_string(h.tx_seq) + " op" +
               std::to_string(static_cast<int>(h.op)) + " " + h.kind + "/" + h.key + " v" +
               std::to_string(h.record_version) + " =" + std::string(h.value.begin(), h.value.end()) + "\n";
    }
    for (const char* key : {"a", "b", "c"}) {
        for (std::uint64_t at = s.history_floor_seq(); at <= s.seq(); ++at) {
            std::optional<Record> rec;
            if (s.get_at("k", key, at, rec).is_ok()) {
                out += "at " + std::to_string(at) + " k/" + key + " " +
                       (rec ? std::string(rec->value.begin(), rec->value.end()) : std::string("-")) + "\n";
            }
        }
    }
    return out;
}

// One transaction of a seeded mix: puts and erases over two kinds, some keys rewritten often.
void commit_step(Store& s, int i) {
    const Status st = s.transact([i](Transaction& tx) {
        const std::string key = std::string(1, static_cast<char>('a' + (i % 3)));
        if (i % 7 == 6) {
            Status e = tx.erase("k", key);
            if (!e.is_ok()) return e;
        } else {
            Status p = tx.put("k", key, bytes_of("v" + std::to_string(i)));
            if (!p.is_ok()) return p;
        }
        return tx.put("j", "n" + std::to_string(i % 11), bytes_of(std::string(static_cast<std::size_t>(i % 5), 'x') +
                                                                  std::to_string(i)));
    });
    CHECK(st.is_ok());
}

OpenOptions manual_opts() {
    OpenOptions o;
    o.auto_compact_bytes = 0;
    o.max_history_entries = 9;  // history trims inside the run, so the snapshot carries floor records
    return o;
}

Store& reopen(Fs& fs, const std::string& dir, std::unique_ptr<Store>& s, const OpenOptions& o) {
    if (s != nullptr) CHECK(s->close().is_ok());
    s.reset();
    CHECK(Store::open(fs, dir, o, s).is_ok());
    return *s;
}

// The whole protocol: commits go on while the snapshot is built; the snapshot holds seq S; the new log holds exactly
// the commits made since; a reopen sees everything as the live store did.
void test_commits_go_on_while_the_snapshot_is_built() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "c", manual_opts(), s).is_ok());
    for (int i = 1; i <= 12; ++i) commit_step(*s, i);

    std::shared_ptr<Compaction> job;
    CHECK(s->begin_compaction(job).is_ok());
    CHECK(job != nullptr && job->seq() == 12 && job->phase() == Compaction::Phase::Queued);
    CHECK(s->current_compaction() == job);
    for (int i = 13; i <= 16; ++i) commit_step(*s, i);  // the owner thread is never held up
    CHECK(s->get("k", "a").has_value() || s->get("k", "b").has_value());

    CHECK(job->run().is_ok());
    CHECK(job->phase() == Compaction::Phase::Built);
    CHECK(job->snapshot_bytes() > 0);
    // The worker made the snapshot at 12 durable and copied the batches durable by then (13..16) into log.new;
    // the log itself is untouched until finish.
    CHECK(snapshot_seq(mem, "c") == 12 && !has_file(mem, "c", "snapshot.tmp"));
    CHECK((log_seqs(mem, "c") == std::vector<std::uint64_t>{1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16}));
    Bytes copied;
    CHECK(mem.read_whole("c/log.new", copied).is_ok() && copied.size() > 0);
    for (int i = 17; i <= 18; ++i) commit_step(*s, i);  // finish appends these after the worker's copy
    const std::string live = dump(*s);

    CHECK(s->finish_compaction(job).is_ok());
    CHECK(s->current_compaction() == nullptr);
    CHECK(snapshot_seq(mem, "c") == 12);
    CHECK((log_seqs(mem, "c") == std::vector<std::uint64_t>{13, 14, 15, 16, 17, 18}));
    CHECK(floor_seq(mem, "c") == 18);
    CHECK(!has_file(mem, "c", "snapshot.tmp") && !has_file(mem, "c", "log.new"));
    CHECK(dump(*s) == live);

    commit_step(*s, 19);
    const std::string after = dump(*s);
    reopen(mem, "c", s, manual_opts());
    CHECK(dump(*s) == after);

    // A second round over a store that opened from a snapshot, with no commits in between: the log is emptied.
    CHECK(s->begin_compaction(job).is_ok());
    CHECK(job->run().is_ok());
    CHECK(s->finish_compaction(job).is_ok());
    CHECK(snapshot_seq(mem, "c") == 19 && log_seqs(mem, "c").empty());
    reopen(mem, "c", s, manual_opts());
    CHECK(dump(*s) == after);
    std::printf("  PASS test_commits_go_on_while_the_snapshot_is_built\n");
}

// A crash at any step of the build or the publish, with any subset of the directory operations not yet synced
// surviving, opens to every acknowledged commit, exactly as the live store held them.
void test_crash_anywhere_opens_as_before() {
    MemFs original;
    std::unique_ptr<Store> s;
    CHECK(Store::open(original, "x", manual_opts(), s).is_ok());
    for (int i = 1; i <= 10; ++i) commit_step(*s, i);
    // A first compaction, so the run replaces an existing snapshot.
    CHECK(s->compact().is_ok());
    for (int i = 11; i <= 14; ++i) commit_step(*s, i);

    std::string want;
    unsigned images = 0;
    bool armed = false;  // only inside the build and the publish: a crash inside a commit is store_test's
    original.set_step_observer([&](const char* step, const std::string&) {
        if (!armed || std::strcmp(step, "read") == 0 || std::strcmp(step, "list") == 0) return;
        const unsigned pending = static_cast<unsigned>(original.pending_dir_op_count());
        CHECK(pending <= 4);
        for (unsigned mask = 0; mask < (1u << pending); ++mask) {
            MemFs image = original;
            image.set_step_observer({});
            MemFs::CrashPlan plan;
            for (unsigned bit = 0; bit < pending; ++bit) plan.keep_dir_ops.push_back((mask & (1u << bit)) != 0);
            image.crash(plan);
            std::unique_ptr<Store> recovered;
            CHECK(Store::open(image, "x", manual_opts(), recovered).is_ok());
            CHECK(dump(*recovered) == want);
            CHECK(!has_file(image, "x", "snapshot.tmp") && !has_file(image, "x", "log.new"));
            // The recovered store works and compacts again.
            commit_step(*recovered, 99);
            std::shared_ptr<Compaction> again;
            CHECK(recovered->begin_compaction(again).is_ok());
            CHECK(again->run().is_ok());
            CHECK(recovered->finish_compaction(again).is_ok());
            CHECK(recovered->close().is_ok());
            ++images;
        }
    });

    std::shared_ptr<Compaction> job;
    CHECK(s->begin_compaction(job).is_ok());
    for (int i = 15; i <= 17; ++i) commit_step(*s, i);
    want = dump(*s);
    armed = true;
    CHECK(job->run().is_ok());  // crash images taken while snapshot.tmp is written
    armed = false;
    CHECK(images > 0);
    commit_step(*s, 18);
    want = dump(*s);
    const unsigned before_publish = images;
    armed = true;
    CHECK(s->finish_compaction(job).is_ok());  // crash images taken at every publish step
    armed = false;
    original.set_step_observer({});
    CHECK(images > before_publish + 8);
    CHECK(snapshot_seq(original, "x") == 14);
    CHECK((log_seqs(original, "x") == std::vector<std::uint64_t>{15, 16, 17, 18}));
    CHECK(dump(*s) == want);
    CHECK(s->close().is_ok());
    std::printf("  PASS test_crash_anywhere_opens_as_before (%u crash images)\n", images);
}

// A build that fails, is stopped, or is abandoned leaves the store's files and memory as they were.
void test_failed_or_abandoned_compaction_leaves_the_store_unchanged() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "f", manual_opts(), s).is_ok());
    for (int i = 1; i <= 8; ++i) commit_step(*s, i);
    const auto log_before = log_seqs(mem, "f");
    const std::uint64_t bytes_before = s->log_bytes();

    // 1. The snapshot.tmp write fails.
    std::shared_ptr<Compaction> job;
    CHECK(s->begin_compaction(job).is_ok());
    mem.fail_next_write(1);
    CHECK(!job->run().is_ok());
    mem.clear_faults();
    CHECK(job->phase() == Compaction::Phase::Failed);
    CHECK(!has_file(mem, "f", "snapshot") && !has_file(mem, "f", "snapshot.tmp"));
    CHECK(log_seqs(mem, "f") == log_before && s->log_bytes() == bytes_before);
    CHECK(!s->finish_compaction(job).is_ok());
    CHECK(s->current_compaction() == nullptr && !s->failed());

    // 2. The build is told to stop.
    CHECK(s->begin_compaction(job).is_ok());
    std::atomic<bool> cancel{true};
    const Status stopped = job->run(&cancel);
    CHECK(!stopped.is_ok() && stopped.code() == Status::Code::Refused);
    CHECK(!has_file(mem, "f", "snapshot") && !has_file(mem, "f", "snapshot.tmp"));
    CHECK(!s->finish_compaction(job).is_ok() && s->current_compaction() == nullptr);

    // 3. Abandoned before it ran: it never runs, and the slot is free at once.
    CHECK(s->begin_compaction(job).is_ok());
    s->abandon_compaction(job);
    CHECK(s->current_compaction() == nullptr && job->phase() == Compaction::Phase::Stopped);
    CHECK(!job->run().is_ok());
    CHECK(!has_file(mem, "f", "snapshot.tmp"));

    // 4. Abandoned once built: finishing it is refused and the log is never replaced. Its snapshot, durable at the
    //    marked seq while the old log still holds every batch, opens to the same records.
    CHECK(s->begin_compaction(job).is_ok());
    CHECK(job->run().is_ok());
    s->abandon_compaction(job);
    CHECK(s->current_compaction() == nullptr);
    CHECK(!s->finish_compaction(job).is_ok());
    CHECK(snapshot_seq(mem, "f") == 8);
    CHECK(log_seqs(mem, "f") == log_before);

    commit_step(*s, 9);
    const std::string live = dump(*s);
    reopen(mem, "f", s, manual_opts());
    CHECK(dump(*s) == live);
    CHECK(!has_file(mem, "f", "snapshot.tmp") && !has_file(mem, "f", "log.new"));
    std::printf("  PASS test_failed_or_abandoned_compaction_leaves_the_store_unchanged\n");
}

// One compaction at a time, by either path; a stale or foreign job is never published.
void test_one_compaction_at_a_time() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "o", manual_opts(), s).is_ok());
    for (int i = 1; i <= 5; ++i) commit_step(*s, i);
    std::shared_ptr<Compaction> job;
    std::shared_ptr<Compaction> second;
    CHECK(s->begin_compaction(job).is_ok());
    CHECK(s->begin_compaction(second).code() == Status::Code::Refused && second == nullptr);
    CHECK(s->compact().code() == Status::Code::Refused);
    CHECK(s->finish_compaction(job).code() == Status::Code::Refused);  // not built yet
    CHECK(job->run().is_ok());
    CHECK(job->run().code() == Status::Code::Refused);                 // runs once

    MemFs other_mem;
    std::unique_ptr<Store> other;
    CHECK(Store::open(other_mem, "o", manual_opts(), other).is_ok());
    CHECK(other->finish_compaction(job).code() == Status::Code::Refused);  // another store's job
    CHECK(other->close().is_ok());

    CHECK(s->finish_compaction(job).is_ok());
    CHECK(s->finish_compaction(job).code() == Status::Code::Refused);  // published once
    CHECK(s->compact().is_ok());

    std::unique_ptr<Store> ro;
    CHECK(s->close().is_ok());
    OpenOptions ro_opts = manual_opts();
    ro_opts.read_only = true;
    CHECK(Store::open(mem, "o", ro_opts, ro).is_ok());
    CHECK(ro->begin_compaction(job).code() == Status::Code::Refused);
    CHECK(ro->close().is_ok());
    std::printf("  PASS test_one_compaction_at_a_time\n");
}

// Closing with a compaction out lets the store go cleanly; its build no longer runs.
void test_close_with_a_compaction_out() {
    for (const bool built : {false, true}) {
        MemFs mem;
        std::unique_ptr<Store> s;
        CHECK(Store::open(mem, "q", manual_opts(), s).is_ok());
        for (int i = 1; i <= 6; ++i) commit_step(*s, i);
        std::shared_ptr<Compaction> job;
        CHECK(s->begin_compaction(job).is_ok());
        if (built) CHECK(job->run().is_ok());
        const std::string live = dump(*s);
        CHECK(s->close().is_ok());
        CHECK(job->abandoned());
        if (!built) CHECK(!job->run().is_ok());
        CHECK(s->finish_compaction(job).code() == Status::Code::Refused);
        reopen(mem, "q", s, manual_opts());
        CHECK(dump(*s) == live);
        CHECK(has_file(mem, "q", "snapshot") == built && !has_file(mem, "q", "snapshot.tmp"));
        CHECK(!has_file(mem, "q", "log.new"));
        CHECK(s->close().is_ok());
    }
    std::printf("  PASS test_close_with_a_compaction_out\n");
}

// A filesystem that fails the renames to one name, or the n-th directory sync from now.
class FaultFs : public Fs {
public:
    explicit FaultFs(MemFs& inner) : inner_(inner) {}
    std::string fail_rename_to;
    int fail_syncdir_in = 0;  // fail the n-th directory sync from now (the sync itself is not done)
    Status make_dir(const std::string& d) override { return inner_.make_dir(d); }
    Status list(const std::string& d, std::vector<std::string>& n) override { return inner_.list(d, n); }
    Status read_whole(const std::string& p, Bytes& o) override { return inner_.read_whole(p, o); }
    Status write_new(const std::string& p, ByteSpan d) override { return inner_.write_new(p, d); }
    Status rename(const std::string& f, const std::string& t) override {
        if (!fail_rename_to.empty() && name_of(t) == fail_rename_to) return Status::failed("injected rename failure");
        return inner_.rename(f, t);
    }
    Status remove(const std::string& p) override { return inner_.remove(p); }
    Status sync_dir(const std::string& d) override {
        if (fail_syncdir_in > 0 && --fail_syncdir_in == 0) return Status::failed("injected directory sync failure");
        return inner_.sync_dir(d);
    }
    Status open_append(const std::string& p, std::unique_ptr<AppendFile>& o, std::uint64_t* sz) override {
        return inner_.open_append(p, o, sz);
    }
    Status truncate_and_sync(const std::string& p, std::uint64_t b) override { return inner_.truncate_and_sync(p, b); }
    Status lock(const std::string& d, LockMode m, std::unique_ptr<FileLock>& o) override { return inner_.lock(d, m, o); }
    Status adopt_lock(const std::string& d, int fd, std::unique_ptr<FileLock>& o) override {
        return inner_.adopt_lock(d, fd, o);
    }

private:
    MemFs& inner_;
};

// A step that fails before anything durable changed leaves the store going on unchanged. A directory step that fails
// after (the worker's snapshot sync, the floor's removal, the log's swap) is sticky, as in v1: the store refuses
// writes until reopened, and reopens to every commit.
void test_publish_failures() {
    // Not sticky: the worker's snapshot rename fails, so nothing durable changed.
    {
        MemFs mem;
        FaultFs fs(mem);
        std::unique_ptr<Store> s;
        CHECK(Store::open(fs, "p", manual_opts(), s).is_ok());
        for (int i = 1; i <= 7; ++i) commit_step(*s, i);
        std::shared_ptr<Compaction> job;
        CHECK(s->begin_compaction(job).is_ok());
        fs.fail_rename_to = "snapshot";
        CHECK(!job->run().is_ok() && !job->sticky_failure());
        fs.fail_rename_to.clear();
        commit_step(*s, 8);
        CHECK(!s->finish_compaction(job).is_ok());
        CHECK(!s->failed() && s->current_compaction() == nullptr);
        CHECK(!has_file(mem, "p", "snapshot") && !has_file(mem, "p", "snapshot.tmp"));
        CHECK(log_seqs(mem, "p").size() == 8);
        commit_step(*s, 9);
        CHECK(s->close().is_ok());
    }
    // Sticky, each in turn: 1 the worker's snapshot directory sync; 2 the floor removal's directory sync;
    // 3 the log swap's rename; 4 the log swap's directory sync.
    for (int which = 1; which <= 4; ++which) {
        MemFs mem;
        FaultFs fs(mem);
        std::unique_ptr<Store> s;
        CHECK(Store::open(fs, "p", manual_opts(), s).is_ok());
        for (int i = 1; i <= 7; ++i) commit_step(*s, i);
        std::shared_ptr<Compaction> job;
        CHECK(s->begin_compaction(job).is_ok());
        if (which == 1) fs.fail_syncdir_in = 1;
        const bool built = job->run().is_ok();
        CHECK(built == (which != 1) && job->sticky_failure() == (which == 1));
        if (built) commit_step(*s, 8);
        const std::string live = dump(*s);
        if (which == 2) fs.fail_syncdir_in = 1;
        if (which == 3) fs.fail_rename_to = "log";
        if (which == 4) fs.fail_syncdir_in = 2;
        CHECK(!s->finish_compaction(job).is_ok());
        fs.fail_rename_to.clear();
        fs.fail_syncdir_in = 0;
        CHECK(s->failed());
        CHECK(!s->transact([](Transaction& tx) { return tx.put("k", "a", bytes_of("late")); }).is_ok());
        s->abandon_lock_for_test();
        s.reset();
        mem.clean_reboot();
        CHECK(Store::open(mem, "p", manual_opts(), s).is_ok());
        CHECK(dump(*s) == live);
        CHECK(s->close().is_ok());
    }
    std::printf("  PASS test_publish_failures\n");
}

// A commit past auto_compact_bytes hands its compaction to the runner instead of compacting in line, one at a time;
// a runner that will not take it leaves the slot free for a later commit.
void test_commit_hands_the_compaction_to_the_runner() {
    MemFs mem;
    OpenOptions o = manual_opts();
    o.auto_compact_bytes = 300;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "r", o, s).is_ok());
    std::vector<std::shared_ptr<Compaction>> taken;
    bool take = false;
    s->set_compaction_runner([&](std::shared_ptr<Compaction> job) {
        if (!take) return false;
        taken.push_back(std::move(job));
        return true;
    });
    int i = 0;
    while (s->log_bytes() < 300) commit_step(*s, ++i);
    // The runner refused: no compaction is out, nothing was compacted in line.
    CHECK(taken.empty() && s->current_compaction() == nullptr && !has_file(mem, "r", "snapshot"));

    take = true;
    commit_step(*s, ++i);
    CHECK(taken.size() == 1 && s->current_compaction() == taken[0]);
    CHECK(taken[0]->phase() == Compaction::Phase::Queued);
    CHECK(!has_file(mem, "r", "snapshot") && !has_file(mem, "r", "snapshot.tmp"));
    const std::uint64_t marked = taken[0]->seq();
    for (int k = 0; k < 2; ++k) commit_step(*s, ++i);
    CHECK(taken.size() == 1);  // one at a time
    CHECK(taken[0]->run().is_ok());
    CHECK(s->finish_compaction(taken[0]).is_ok());
    CHECK(snapshot_seq(mem, "r") == marked);
    CHECK(log_seqs(mem, "r").size() == 2 && s->log_bytes() < 300);

    // Without a runner the commit compacts in line, as before.
    s->set_compaction_runner({});
    while (!has_file(mem, "r", "snapshot") || snapshot_seq(mem, "r") == marked) commit_step(*s, ++i);
    CHECK(s->current_compaction() == nullptr && log_seqs(mem, "r").empty());
    CHECK(s->close().is_ok());
    std::printf("  PASS test_commit_hands_the_compaction_to_the_runner\n");
}

// As v1.0.80 (src/store/store.cpp:866-881): after an automatic compaction that did not publish (its snapshot failed),
// the next waits until the log has grown by another auto_compact_bytes; one that publishes clears the wait; one that
// was stopped or abandoned does not move it. Both paths.
void test_refused_compaction_backs_off() {
    constexpr std::uint64_t kAuto = 300;
    // In line (no runner).
    {
        MemFs mem;
        FaultFs fs(mem);
        OpenOptions o = manual_opts();
        o.auto_compact_bytes = kAuto;
        std::unique_ptr<Store> s;
        CHECK(Store::open(fs, "b", o, s).is_ok());
        CHECK(s->compaction_due_at() == kAuto);
        fs.fail_rename_to = "snapshot";  // every snapshot fails before anything durable changed
        int i = 0;
        while (s->log_bytes() < kAuto) commit_step(*s, ++i);
        CHECK(!has_file(mem, "b", "snapshot") && !s->failed());
        const std::uint64_t due = s->compaction_due_at();
        CHECK(due == s->log_bytes() + kAuto);
        fs.fail_rename_to.clear();
        for (;;) {
            commit_step(*s, ++i);
            if (has_file(mem, "b", "snapshot")) break;
            CHECK(s->log_bytes() < due);  // no attempt before the log reaches the backed-off length
        }
        CHECK(s->compaction_due_at() == kAuto && log_seqs(mem, "b").empty());
        CHECK(s->close().is_ok());
    }
    // Off the owner's thread: the runner counts every attempt.
    {
        MemFs mem;
        FaultFs fs(mem);
        OpenOptions o = manual_opts();
        o.auto_compact_bytes = kAuto;
        std::unique_ptr<Store> s;
        CHECK(Store::open(fs, "b", o, s).is_ok());
        std::vector<std::shared_ptr<Compaction>> taken;
        s->set_compaction_runner([&](std::shared_ptr<Compaction> job) {
            taken.push_back(std::move(job));
            return true;
        });
        fs.fail_rename_to = "snapshot";
        int i = 0;
        while (taken.empty()) commit_step(*s, ++i);
        const Status failed = taken[0]->run();
        CHECK(!failed.is_ok() && taken[0]->backs_off() && !taken[0]->sticky_failure());
        CHECK(!s->finish_compaction(taken[0]).is_ok() && !s->failed());
        const std::uint64_t due = s->compaction_due_at();
        CHECK(due == s->log_bytes() + kAuto);
        fs.fail_rename_to.clear();
        while (taken.size() == 1) {
            CHECK(s->log_bytes() < due);
            commit_step(*s, ++i);
        }
        CHECK(taken.size() == 2 && s->log_bytes() >= due);  // the first attempt after the wait, and no sooner
        CHECK(taken[1]->run().is_ok());
        CHECK(s->finish_compaction(taken[1]).is_ok());
        CHECK(s->compaction_due_at() == kAuto);

        // Stopped, or abandoned before it ran: no wait.
        while (taken.size() == 2) commit_step(*s, ++i);
        std::atomic<bool> stop{true};
        CHECK(!taken[2]->run(&stop).is_ok() && !taken[2]->backs_off());
        CHECK(!s->finish_compaction(taken[2]).is_ok());
        CHECK(s->compaction_due_at() == kAuto);
        commit_step(*s, ++i);
        CHECK(taken.size() == 4);  // the log is still past the threshold: the very next commit tries again
        s->abandon_compaction(taken[3]);
        CHECK(!taken[3]->backs_off() && s->compaction_due_at() == kAuto);
        commit_step(*s, ++i);
        CHECK(taken.size() == 5);
        CHECK(s->close().is_ok());
    }
    std::printf("  PASS test_refused_compaction_backs_off\n");
}

// A snapshot past SNA2's reach (the 2 GiB of audit 06 M9, here a test limit of 150 bytes) is built off the loop as
// Store::compact builds it: streamed, as SNA3, never refused for its size. The next compaction reads that SNA3
// snapshot as its base, and every open sees what the live store did.
std::string snapshot_magic(Fs& fs, const std::string& dir) {
    Bytes snap;
    if (!fs.read_whole(dir + "/snapshot", snap).is_ok() || snap.size() < 4) return "";
    return std::string(snap.begin(), snap.begin() + 4);
}

void test_wide_snapshot_off_the_loop() {
    MemFs mem;
    std::unique_ptr<Store> s;
    CHECK(Store::open(mem, "w", manual_opts(), s).is_ok());
    for (int i = 1; i <= 12; ++i) commit_step(*s, i);
    s->set_max_payload_for_test(150);  // every batch fits; no snapshot fits SNA2

    int i = 12;
    for (int round = 0; round < 2; ++round) {
        std::shared_ptr<Compaction> job;
        CHECK(s->begin_compaction(job).is_ok());
        const std::uint64_t at = job->seq();
        commit_step(*s, ++i);  // during the build
        CHECK(job->run().is_ok());
        CHECK(job->snapshot_bytes() > 150);
        commit_step(*s, ++i);
        CHECK(s->finish_compaction(job).is_ok());
        CHECK(snapshot_magic(mem, "w") == "SNA3" && snapshot_seq(mem, "w") == at);
        CHECK(log_seqs(mem, "w") == (std::vector<std::uint64_t>{at + 1, at + 2}));
        const std::string live = dump(*s);
        reopen(mem, "w", s, manual_opts());
        CHECK(dump(*s) == live);
        s->set_max_payload_for_test(150);
        commit_step(*s, ++i);
    }
    CHECK(s->close().is_ok());
    std::printf("  PASS test_wide_snapshot_off_the_loop\n");
}

// ---- functional: a real worker thread over the real filesystem ----

void test_os_build_on_a_worker_thread() {
    namespace stdfs = std::filesystem;
    const std::string dir = (stdfs::current_path() / "compaction_os").string();
    std::error_code ec;
    stdfs::remove_all(dir, ec);
    auto fs = make_os_fs();
    OpenOptions o;
    o.auto_compact_bytes = 0;
    std::unique_ptr<Store> s;
    CHECK(Store::open(*fs, dir, o, s).is_ok());
    for (int batch = 0; batch < 40; ++batch) {
        CHECK(s->transact([batch](Transaction& tx) {
            for (int k = 0; k < 50; ++k) {
                Status p = tx.put("k", "r" + std::to_string(batch * 50 + k), Bytes(200, static_cast<std::uint8_t>(k)));
                if (!p.is_ok()) return p;
            }
            return Status::ok();
        }).is_ok());
    }
    std::shared_ptr<Compaction> job;
    CHECK(s->begin_compaction(job).is_ok());
    auto built = std::async(std::launch::async, [job] { return job->run().is_ok(); });
    // The owner commits and reads while the worker builds.
    for (int k = 0; k < 100; ++k) {
        CHECK(s->transact([k](Transaction& tx) { return tx.put("j", "w" + std::to_string(k), bytes_of("w")); }).is_ok());
        CHECK(s->get("k", "r" + std::to_string(k * 7)).has_value());
    }
    CHECK(built.wait_for(std::chrono::seconds(60)) == std::future_status::ready);
    CHECK(built.get());
    CHECK(s->finish_compaction(job).is_ok());
    CHECK(snapshot_seq(*fs, dir) == 40);
    CHECK(log_seqs(*fs, dir).size() == 100);
    CHECK(s->close().is_ok());
    s.reset();
    CHECK(Store::open(*fs, dir, o, s).is_ok());
    CHECK(s->seq() == 140 && s->list("k").size() == 2000 && s->list("j").size() == 100);

    // close() while a build runs: it stops the build and waits for it to end; the store reopens as it was.
    CHECK(s->begin_compaction(job).is_ok());
    auto racing = std::async(std::launch::async, [job] { return job->run(); });
    CHECK(s->close().is_ok());
    CHECK(racing.wait_for(std::chrono::seconds(60)) == std::future_status::ready);
    (void)racing.get();
    CHECK(job->phase() != Compaction::Phase::Building);
    s.reset();
    CHECK(Store::open(*fs, dir, o, s).is_ok());
    CHECK(s->seq() == 140 && s->list("k").size() == 2000);
    CHECK(!has_file(*fs, dir, "snapshot.tmp"));
    CHECK(s->close().is_ok());
    s.reset();
    stdfs::remove_all(dir, ec);
    std::printf("  PASS test_os_build_on_a_worker_thread\n");
}

} // namespace

int main(int argc, char** argv) {
    const bool unit = argc < 2 || std::strcmp(argv[1], "--functional") != 0;
    const bool functional = argc < 2 || std::strcmp(argv[1], "--unit") != 0;
    if (unit) {
        std::printf("Running app_store compaction unit tests:\n");
        test_commits_go_on_while_the_snapshot_is_built();
        test_crash_anywhere_opens_as_before();
        test_failed_or_abandoned_compaction_leaves_the_store_unchanged();
        test_one_compaction_at_a_time();
        test_close_with_a_compaction_out();
        test_publish_failures();
        test_commit_hands_the_compaction_to_the_runner();
        test_refused_compaction_backs_off();
        test_wide_snapshot_off_the_loop();
    }
    if (functional) {
        std::printf("Running app_store compaction functional tests:\n");
        test_os_build_on_a_worker_thread();
    }
    CHECK(g_checks > 0);
    std::printf("ALL PASSED (%d assertions)\n", g_checks);
    return 0;
}
