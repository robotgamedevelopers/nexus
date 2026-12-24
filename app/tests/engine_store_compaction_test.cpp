// The engine's loop never builds a store snapshot (roadmap row 3.6, t-sp-loop, part "compaction";
// app/engine/store_compaction.h). The async job coordinator runs on its manual executor: the test is the loop, and
// says when the worker runs and when completions drain. No real time, no threads, no files (MemFs).
#include "app/engine/async_jobs.h"
#include "app/engine/engine.h"
#include "app/engine/store_compaction.h"
#include "app/store/store.h"
#include "tests/check.h"

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace engine = nexus::app::engine;
namespace store = nexus::app::store;

namespace {

store::Bytes bytes_of(const std::string& s) { return store::Bytes(s.begin(), s.end()); }

bool has_file(store::Fs& fs, const std::string& dir, const char* name) {
    std::vector<std::string> names;
    if (!fs.list(dir, names).is_ok()) return false;
    for (const auto& n : names) {
        if (n == name) return true;
    }
    return false;
}

bool commit(store::Store& s, int i) {
    return s.transact([i](store::Transaction& tx) {
        return tx.put("k", "key-" + std::to_string(i % 17), bytes_of("value-" + std::to_string(i)));
    }).is_ok();
}

// MemFs with one injectable fault: the n-th directory sync from now fails, undone.
class SyncDirFaultFs final : public store::Fs {
public:
    explicit SyncDirFaultFs(store::MemFs& inner) : inner_(inner) {}
    int fail_syncdir_in = 0;
    store::Status make_dir(const std::string& d) override { return inner_.make_dir(d); }
    store::Status list(const std::string& d, std::vector<std::string>& n) override { return inner_.list(d, n); }
    store::Status read_whole(const std::string& p, store::Bytes& o) override { return inner_.read_whole(p, o); }
    store::Status write_new(const std::string& p, store::ByteSpan d) override { return inner_.write_new(p, d); }
    store::Status rename(const std::string& f, const std::string& t) override { return inner_.rename(f, t); }
    store::Status remove(const std::string& p) override { return inner_.remove(p); }
    store::Status sync_dir(const std::string& d) override {
        if (fail_syncdir_in > 0 && --fail_syncdir_in == 0) return store::Status::failed("injected directory sync failure");
        return inner_.sync_dir(d);
    }
    store::Status open_append(const std::string& p, std::unique_ptr<store::AppendFile>& o, std::uint64_t* sz) override {
        return inner_.open_append(p, o, sz);
    }
    store::Status truncate_and_sync(const std::string& p, std::uint64_t b) override {
        return inner_.truncate_and_sync(p, b);
    }
    store::Status lock(const std::string& d, store::LockMode m, std::unique_ptr<store::FileLock>& o) override {
        return inner_.lock(d, m, o);
    }
    store::Status adopt_lock(const std::string& d, int fd, std::unique_ptr<store::FileLock>& o) override {
        return inner_.adopt_lock(d, fd, o);
    }

private:
    store::MemFs& inner_;
};

struct Harness {
    store::MemFs mem;
    SyncDirFaultFs fs{mem};
    std::shared_ptr<engine::AsyncJobCoordinator> jobs = std::make_shared<engine::AsyncJobCoordinator>(true);
    engine::AsyncConnectionTag conn = jobs->open_connection(0);
    std::unique_ptr<store::Store> s;
    std::vector<store::Status> published;
    int next = 0;

    Harness() {
        store::OpenOptions o;
        o.auto_compact_bytes = 1024;
        CHECK(store::Store::open(fs, "store", o, s).is_ok());
        s->set_compaction_runner(engine::make_store_compaction_runner(
            [this] { return jobs; }, conn, [] { return std::uint64_t{5000}; }, *s,
            [this](const store::Status& st) { published.push_back(st); }));
    }
    ~Harness() {
        // As the engine does: the coordinator lets its closures go before the store closes.
        jobs->shutdown();
        if (s) (void)s->close();
    }
    // Commits until one passes the threshold and hands its compaction over.
    void commit_until_handed_over() {
        for (int guard = 0; guard < 1000 && s->current_compaction() == nullptr; ++guard) CHECK(commit(*s, ++next));
        CHECK(s->current_compaction() != nullptr);
    }
};

// The loop answers commits and reads all the while the compaction is out; the loop publishes it when it drains.
void test_loop_answers_while_the_compaction_is_out() {
    Harness h;
    h.commit_until_handed_over();
    const auto job = h.s->current_compaction();
    // The commit that crossed the threshold returned with the work queued, not done.
    CHECK(job->phase() == store::Compaction::Phase::Queued);
    CHECK(h.jobs->running_job_count() == 1);
    CHECK(!has_file(h.mem, "store", "snapshot") && !has_file(h.mem, "store", "snapshot.tmp"));
    const auto snaps = h.jobs->snapshot_jobs();
    CHECK(snaps.size() == 1 && snaps[0].ai_name == engine::kStoreCompactionSeat &&
          snaps[0].tool_name == engine::kStoreCompactionTool && snaps[0].deadline_ms == 0);

    // A long compaction: the worker has not run. The loop goes on answering, and begins no second one.
    for (int k = 0; k < 50; ++k) {
        CHECK(commit(*h.s, ++h.next));
        CHECK(h.s->get("k", "key-" + std::to_string(h.next % 17)).has_value());
    }
    CHECK(h.s->current_compaction() == job && h.jobs->running_job_count() == 1);

    // The worker builds, makes the snapshot durable and copies the log after it into log.new; the log is replaced
    // only when the loop drains the reply.
    CHECK(h.jobs->run_next_manual_work());
    CHECK(job->phase() == store::Compaction::Phase::Built);
    CHECK(has_file(h.mem, "store", "snapshot") && has_file(h.mem, "store", "log.new"));
    for (int k = 0; k < 3; ++k) CHECK(commit(*h.s, ++h.next));
    const std::uint64_t seq_before = h.s->seq();
    const std::uint64_t log_before = h.s->log_bytes();

    CHECK(h.jobs->drain_completions() == 1);
    CHECK(h.published.size() == 1 && h.published[0].is_ok());
    CHECK(h.s->current_compaction() == nullptr);
    CHECK(has_file(h.mem, "store", "snapshot") && !has_file(h.mem, "store", "log.new"));
    CHECK(h.s->seq() == seq_before);
    CHECK(h.s->log_bytes() < log_before);  // the log holds only the 53 commits made since the mark

    // Every commit is there after a reopen.
    std::vector<store::Record> live = h.s->list("k");
    CHECK(h.s->close().is_ok());
    h.s.reset();
    store::OpenOptions o;
    o.auto_compact_bytes = 0;
    CHECK(store::Store::open(h.mem, "store", o, h.s).is_ok());
    CHECK(h.s->seq() == seq_before);
    const std::vector<store::Record> reopened = h.s->list("k");
    CHECK(reopened.size() == live.size());
    for (std::size_t i = 0; i < live.size() && i < reopened.size(); ++i) {
        CHECK(reopened[i].key == live[i].key && reopened[i].value == live[i].value &&
              reopened[i].version == live[i].version);
    }
}

// Shutdown, a closed connection, or a refused submission abandon the compaction: the store is as it was, and the
// slot comes free so a later commit can begin another.
void test_abandoned_compactions_free_the_slot() {
    {
        Harness h;
        h.commit_until_handed_over();
        const auto job = h.s->current_compaction();
        h.jobs->shutdown();  // the engine closing
        CHECK(job->abandoned() && h.s->current_compaction() == nullptr);
        CHECK(!has_file(h.mem, "store", "snapshot"));
        CHECK(commit(*h.s, ++h.next));  // the runner is refused now; the commit still lands
        CHECK(h.s->current_compaction() == nullptr && h.published.empty());
    }
    {
        Harness h;
        h.commit_until_handed_over();
        const auto job = h.s->current_compaction();
        CHECK(h.jobs->run_next_manual_work());
        CHECK(job->phase() == store::Compaction::Phase::Built);
        const std::uint64_t log_before = h.s->log_bytes();
        h.jobs->on_connection_closed(0);  // the reply is never delivered
        CHECK(h.jobs->drain_completions() == 0);
        CHECK(h.s->current_compaction() == nullptr && job->abandoned());
        CHECK(h.s->log_bytes() == log_before && h.published.empty() && !h.s->failed());
    }
    {
        Harness h;
        h.jobs->set_max_running_jobs_for_test(0);  // every submission is refused
        for (int k = 0; k < 40; ++k) CHECK(commit(*h.s, ++h.next));
        CHECK(h.s->log_bytes() >= 1024 && h.s->current_compaction() == nullptr);
        h.jobs->set_max_running_jobs_for_test(engine::kMaxRunningAsyncJobs);
        h.commit_until_handed_over();
        CHECK(h.jobs->run_next_manual_work());
        CHECK(h.jobs->drain_completions() == 1);
        CHECK(h.published.size() == 1 && h.published[0].is_ok());
        CHECK(has_file(h.mem, "store", "snapshot"));
    }
    {
        // A build that fails is told, with its cause, and frees the slot; the store is unchanged.
        Harness h;
        h.commit_until_handed_over();
        h.mem.fail_next_write(1);
        CHECK(h.jobs->run_next_manual_work());
        h.mem.clear_faults();
        CHECK(h.jobs->drain_completions() == 1);
        CHECK(h.s->current_compaction() == nullptr);
        CHECK(h.published.size() == 1 && !h.published[0].is_ok() &&
              h.published[0].message().rfind("not built: ", 0) == 0);
        CHECK(!has_file(h.mem, "store", "snapshot") && !has_file(h.mem, "store", "snapshot.tmp"));
        // As v1: the next attempt waits until the log has grown by another threshold, then a commit begins it.
        const std::uint64_t due = h.s->compaction_due_at();
        CHECK(due == h.s->log_bytes() + 1024);
        CHECK(commit(*h.s, ++h.next) && h.s->current_compaction() == nullptr && h.jobs->running_job_count() == 0);
        h.commit_until_handed_over();
        CHECK(h.s->log_bytes() >= due);
    }
}

// A compaction whose I/O failure leaves the store's files unknown fails the store (sticky, as in v1) and is told: the
// loop's check after the drain then stops the engine (test_engine_compacts_off_the_loop). One that fails without that
// leaves the store going on.
void test_sticky_failure_fails_the_store() {
    {
        // The worker's directory sync after the snapshot's rename fails: the reply abandons it.
        Harness h;
        h.commit_until_handed_over();
        h.fs.fail_syncdir_in = 1;
        CHECK(h.jobs->run_next_manual_work());
        CHECK(h.jobs->drain_completions() == 1);
        CHECK(h.s->failed() && h.published.size() == 1 && !h.published[0].is_ok());
    }
    {
        // The publish's directory sync after the floor's removal fails: the store fails.
        Harness h;
        h.commit_until_handed_over();
        CHECK(h.jobs->run_next_manual_work());
        h.fs.fail_syncdir_in = 1;
        CHECK(h.jobs->drain_completions() == 1);
        CHECK(h.s->failed() && h.published.size() == 1 && !h.published[0].is_ok());
    }
    {
        // A build that fails without touching what is durable (the snapshot.tmp write) does not fail the store.
        Harness h;
        h.commit_until_handed_over();
        h.mem.fail_next_write(1);
        CHECK(h.jobs->run_next_manual_work());
        h.mem.clear_faults();
        CHECK(h.jobs->drain_completions() == 1);
        CHECK(!h.s->failed());
    }
}

struct Engine {
    explicit Engine(store::Fs& fs, const char* name) {
        const auto root = std::filesystem::current_path() / name;
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
        engine::EngineConfig cfg;
        cfg.state_dir = (root / "state").string();
        cfg.server_guid = "00000000-0000-4000-8000-0000000003a7";
        cfg.async_jobs_manual_executor = true;
        cfg.store_fs_override = &fs;
        eng = std::make_unique<engine::UnifiedServerEngine>(cfg);
        CHECK(eng->open().ok());
    }
    // Commits past the store's own threshold (4 MiB), and says whether a compaction is out.
    bool pass_threshold() {
        for (int k = 0; k < 40 && eng->store().current_compaction() == nullptr; ++k) {
            CHECK(eng->store().transact([k](store::Transaction& tx) {
                return tx.put("filler", "key-" + std::to_string(k % 3), store::Bytes(256u * 1024u, std::uint8_t{'x'}));
            }).is_ok());
        }
        return eng->store().current_compaction() != nullptr;
    }
    std::unique_ptr<engine::UnifiedServerEngine> eng;
};

// The server's own store compacts through its job coordinator: the commit that passes the threshold leaves the work
// queued, and the loop publishes it when it drains. A failure that is sticky is the engine's fail stop.
void test_engine_compacts_off_the_loop() {
    {
        store::MemFs mem;
        Engine e(mem, "engine-compacts");
        CHECK(e.pass_threshold());
        const std::uint64_t log_before = e.eng->store().log_bytes();
        CHECK(log_before > 4u * 1024u * 1024u);  // not compacted by the commit
        CHECK(e.eng->async_jobs().run_next_manual_work());
        CHECK(e.eng->drain_async_completions() == 1);
        CHECK(e.eng->store().current_compaction() == nullptr && e.eng->store().log_bytes() < log_before);
        CHECK(e.eng->fail_stop().ok());
    }
    {
        store::MemFs mem;
        SyncDirFaultFs fs(mem);
        Engine e(fs, "engine-compaction-fails");
        CHECK(e.pass_threshold());
        CHECK(e.eng->async_jobs().run_next_manual_work());
        fs.fail_syncdir_in = 1;
        CHECK(e.eng->drain_async_completions() == 1);
        CHECK(!e.eng->fail_stop().ok());
        const std::string reply = e.eng->handle_rpc("emma", R"({"op":"engine.status"})");
        CHECK(reply.find("store_failed") != std::string::npos);
    }
}

}  // namespace

int main() {
    test_loop_answers_while_the_compaction_is_out();
    test_abandoned_compactions_free_the_slot();
    test_sticky_failure_fails_the_store();
    test_engine_compacts_off_the_loop();
    return check::finish("app_engine_store_compaction_test");
}
