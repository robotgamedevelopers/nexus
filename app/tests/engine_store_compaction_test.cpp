// The engine's loop never builds a store snapshot (roadmap row 3.6, t-sp-loop, part "compaction";
// app/engine/store_compaction.h). The async job coordinator runs on its manual executor: the test is the loop, and
// says when the worker runs and when completions drain. No real time, no threads, no files (MemFs).
#include "app/engine/async_jobs.h"
#include "app/engine/store_compaction.h"
#include "app/store/store.h"
#include "tests/check.h"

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

struct Harness {
    store::MemFs mem;
    std::shared_ptr<engine::AsyncJobCoordinator> jobs = std::make_shared<engine::AsyncJobCoordinator>(true);
    engine::AsyncConnectionTag conn = jobs->open_connection(0);
    std::unique_ptr<store::Store> s;
    std::vector<store::Status> published;
    int next = 0;

    Harness() {
        store::OpenOptions o;
        o.auto_compact_bytes = 1024;
        CHECK(store::Store::open(mem, "store", o, s).is_ok());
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

    // The worker builds; nothing is published until the loop drains the reply.
    CHECK(h.jobs->run_next_manual_work());
    CHECK(job->phase() == store::Compaction::Phase::Built);
    CHECK(has_file(h.mem, "store", "snapshot.tmp") && !has_file(h.mem, "store", "snapshot"));
    for (int k = 0; k < 3; ++k) CHECK(commit(*h.s, ++h.next));
    const std::uint64_t seq_before = h.s->seq();
    const std::uint64_t log_before = h.s->log_bytes();

    CHECK(h.jobs->drain_completions() == 1);
    CHECK(h.published.size() == 1 && h.published[0].is_ok());
    CHECK(h.s->current_compaction() == nullptr);
    CHECK(has_file(h.mem, "store", "snapshot") && !has_file(h.mem, "store", "snapshot.tmp"));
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
        h.jobs->on_connection_closed(0);  // the reply is never delivered
        CHECK(h.jobs->drain_completions() == 0);
        CHECK(h.s->current_compaction() == nullptr && job->abandoned());
        CHECK(!has_file(h.mem, "store", "snapshot") && h.published.empty());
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
        // A build that fails is reported through the reply and frees the slot; the store is unchanged.
        Harness h;
        h.commit_until_handed_over();
        h.mem.fail_next_write(1);
        CHECK(h.jobs->run_next_manual_work());
        h.mem.clear_faults();
        CHECK(h.jobs->drain_completions() == 1);
        CHECK(h.s->current_compaction() == nullptr && h.published.empty());
        CHECK(!has_file(h.mem, "store", "snapshot") && !has_file(h.mem, "store", "snapshot.tmp"));
        // As v1: the next attempt waits until the log has grown by another threshold, then a commit begins it.
        const std::uint64_t due = h.s->compaction_due_at();
        CHECK(due == h.s->log_bytes() + 1024);
        CHECK(commit(*h.s, ++h.next) && h.s->current_compaction() == nullptr && h.jobs->running_job_count() == 0);
        h.commit_until_handed_over();
        CHECK(h.s->log_bytes() >= due);
    }
}

}  // namespace

int main() {
    test_loop_answers_while_the_compaction_is_out();
    test_abandoned_compactions_free_the_slot();
    return check::finish("app_engine_store_compaction_test");
}
