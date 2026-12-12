// The only thing surviving each broker restart is the in-memory filesystem.
// Synthetic job observations exercise bookkeeping without starting a process.
#include "app/broker/mcp_server.h"
#include "app/engine/broker_ledger.h"
#include "app/engine/jobs_store.h"
#include "app/store/fs.h"
#include "check.h"

#include <fstream>
#include <memory>

using namespace nexus::app;

namespace {
struct Observation {
    std::size_t count;
    bool original;
};

bool walk(bool transient, std::vector<Observation>& trace) {
    store::MemFs fs;
    store::OpenOptions options;
    options.create_if_missing = true;
    jobs::ManualClock clock;
    const auto deadline = clock.now_seconds() + 7200;
    std::string original, manual, id, why;
    for (int generation = 0; generation != 3; ++generation) {
        if (generation) {
            fs.clean_reboot();
            clock.advance(1800);
        }
        std::unique_ptr<store::Store> db;
        if (!store::Store::open(fs, "jobs", options, db).is_ok()) return false;
        engine::A2OwnedStore rows(*db);
        jobs::AuditLog audit(clock);
        jobs::OwnedLedger jobs(clock, audit, &rows);
        if (!jobs.load().ok()) return false;
        std::mutex mutex;
        engine::BrokerLedger adapter(jobs, mutex);
        broker::BrokerConfig config;
        if (!transient) config.work_ledger = &adapter;
        broker::McpServer server(std::move(config));
        auto& ledger = server.ledger();
        auto observe = [&] {
            const auto items = ledger.list("a");
            trace.push_back({items.size(), items.size() == 1 && items.front().id == original});
        };
        if (generation == 0) {
            if (!transient) CHECK(ledger.declare("b", "plan", "+7m", "stop", manual, why));
            if (!ledger.started("a", "host", "job", original, why)) return false;
            observe();
        } else if (generation == 1) {
            observe();
            if (!ledger.started("a", "host", "job", id, why)) return false;
            observe();
            if (!transient) {
                CHECK(id == original && id != manual);
                const auto saved = ledger.list("b");
                CHECK(saved.size() == 1 && saved.front().id == manual && saved.front().until == "+7m" &&
                      saved.front().what == "plan" && saved.front().how_to_stop == "stop");
                CHECK(!ledger.release("a", manual, why));
                CHECK(ledger.release("b", manual, why));
                const auto entries = jobs.list("a");
                CHECK(entries.size() == 1 && entries.front().until_unix == deadline);
                const auto listed = ledger.list("a");
                CHECK(listed.size() == 1 && listed.front().until == "+2h");
            }
            if (!ledger.finished("a", "host", "job", id, why)) return false;
            observe();
        } else {
            observe();
            CHECK(ledger.list("b").empty());
            CHECK(ledger.finished("a", "host", "job", id, why) && id.empty());
        }
    }
    return true;
}

void timeout_budget() {
    store::MemFs fs;
    store::OpenOptions options;
    options.create_if_missing = true;
    jobs::ManualClock clock;
    std::string first, id, why;
    constexpr auto limit = jobs::kMaxOwnedDeclarations;
    for (int generation = 0; generation < 2; ++generation) {
        if (generation) {
            fs.clean_reboot();
            clock.advance(7201);
        }
        std::unique_ptr<store::Store> db;
        CHECK(store::Store::open(fs, "jobs", options, db).is_ok());
        if (!db) return;
        engine::A2OwnedStore rows(*db);
        jobs::AuditLog audit(clock);
        jobs::OwnedLedger owned(clock, audit, &rows);
        CHECK_OK(owned.load());
        std::mutex mutex;
        engine::BrokerLedger adapter(owned, mutex);
        broker::BrokerConfig config;
        config.work_ledger = &adapter;
        broker::McpServer server(std::move(config));
        auto& ledger = server.ledger();
        if (!generation) {
            for (std::size_t i = 0; i < limit; ++i) {
                CHECK(ledger.unconfirmed("a", "host", id, why));
                if (!i) first = id;
            }
            CHECK(ledger.list("a").size() == limit);
            CHECK(!ledger.unconfirmed("a", "host", id, why) && !why.empty());
            CHECK(ledger.unconfirmed("b", "host", id, why));
            continue;
        }
        // Past the expected time, reminders must still be visible until manually released.
        const auto saved = owned.list("a");
        CHECK(saved.size() == limit);
        for (const auto& e : saved) CHECK(e.past_until && e.ssh_host == "host" && e.ssh_job.empty());
        CHECK(!ledger.unconfirmed("a", "host", id, why));
        CHECK(!owned.note_ssh_job_finished("a", "host", "").ok());
        CHECK(ledger.started("a", "host", "job", id, why));
        CHECK(ledger.declare("a", "sprint", "+1h", "stop", id, why));
        // Manual text identical to a reminder still consumes a normal declaration.
        for (std::size_t i = 2; i < limit; ++i) {
            CHECK(ledger.declare("a", "unconfirmed job on host", "+2h", "check status on host before releasing", id, why));
        }
        CHECK(!ledger.declare("a", "overflow", "+1h", "stop", id, why));
        CHECK(ledger.finished("a", "host", "job", id, why) && !id.empty());
        CHECK(!ledger.unconfirmed("a", "host", id, why));
        CHECK(ledger.release("a", first, why));
        CHECK(ledger.unconfirmed("a", "host", id, why) && id != first);
        CHECK(ledger.list("a").size() == 2 * limit - 1);
    }
}

struct RejectingStore final : jobs::MemoryOwnedStore {
    bool refuse = true;
    jobs::Status remove(const std::string& owner, const std::string& id) override {
        if (refuse) return {jobs::Code::os, 5, "save failed"};
        return MemoryOwnedStore::remove(owner, id);
    }
};

void retry() {
    jobs::ManualClock clock;
    jobs::AuditLog audit(clock);
    RejectingStore rows;
    std::mutex mutex;
    std::string id, manual, job, why;
    {
        jobs::OwnedLedger jobs(clock, audit, &rows);
        CHECK_OK(jobs.load());
        engine::BrokerLedger ledger(jobs, mutex);
        CHECK(ledger.declare("a", "manual", "+7m", "stop", manual, why));
        CHECK(ledger.started("a", "host", "job", job, why) && job != manual);
        CHECK(ledger.started("a", "host2", "job", id, why) && id != job);
        CHECK(ledger.started("b", "host", "job", id, why) && id != job);
        CHECK(!ledger.finished("a", "host", "job", id, why) && !why.empty());
        CHECK(ledger.list("a").size() == 3);
    }
    rows.refuse = false;
    jobs::OwnedLedger jobs(clock, audit, &rows);
    CHECK_OK(jobs.load());
    engine::BrokerLedger ledger(jobs, mutex);
    CHECK(ledger.finished("a", "host", "job", id, why) && id == job);
    CHECK(ledger.finished("a", "host", "job", id, why) && id.empty());
    CHECK(ledger.list("a").size() == 2 && ledger.list("b").size() == 1);
    CHECK(ledger.release("a", manual, why));
    CHECK(ledger.list("a").size() == 1);
}

}  // namespace

int main(int argc, char** argv) {
    const bool transient = argc == 5 && std::string(argv[4]) == "--faulty-volatile";
    if (argc != 1 && argc != 4 && !transient) return 2;
    std::vector<Observation> trace;
    if (!walk(transient, trace) || trace.size() != 5) return 1;
    if (argc == 1) {
        retry();
        timeout_budget();
        for (std::size_t i = 0; i < trace.size(); ++i) {
            CHECK(trace[i].count == (i < 3 ? 1u : 0u));
            CHECK(trace[i].original == (i < 3));
        }
    } else {
        std::ofstream out(argv[3]);
        out << "---- MODULE BrokerLedgerData ----\nObserved == <<\n";
        for (std::size_t i = 0; i < trace.size(); ++i) {
            out << (i ? ", " : "  ") << "[rows |-> " << trace[i].count
                << ", original |-> " << (trace[i].original ? "TRUE" : "FALSE") << "]\n";
        }
        out << ">>\n====\n";
        out.close();
        if (!out) return 1;
        std::printf("records %zu\n", trace.size());
    }
    return check::finish("broker ledger");
}
