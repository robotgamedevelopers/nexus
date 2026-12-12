// Unit test and TLC trace of a restart at the very first durable SSH job row.
// No process, clock or transport is needed. Only the saved store crosses the restart.
#include "check.h"
#include "jobs/jobs.h"
#include "jobs/audit_gate.h"

#include <cstdio>
#include <fstream>
#include <string>

using namespace nexus::app::jobs;

namespace {

struct FaultStore final : MemoryOwnedStore {
    bool fail_meta = false;
    bool fail_upsert = false;
    bool fail_remove = false;
    int writes = 0;
    Status save_meta(std::uint64_t next) override {
        if (fail_meta) return Status{Code::os, 5, "metadata rejected"};
        return MemoryOwnedStore::save_meta(next);
    }
    Status upsert(const OwnedEntry& entry) override {
        ++writes;
        if (fail_upsert) return Status{Code::os, 5, "row rejected"};
        return MemoryOwnedStore::upsert(entry);
    }
    Status remove(const std::string& owner, const std::string& id) override {
        if (fail_remove) return Status{Code::os, 5, "remove failed"};
        return MemoryOwnedStore::remove(owner, id);
    }
};

// Emma's #1386 and #1504 cases, including the distinct restart boundary
// between reserving an ID in metadata and committing the declaration.
void declaration_retry(bool ssh) {
    ManualClock clock;
    AuditLog audit(clock);
    FaultStore store;
    OwnedLedger ledger(clock, audit, &store);
    CHECK_OK(ledger.load());
    OwnedEntry out;
    auto declare = [&] {
        if (ssh) return ledger.note_ssh_job_started("emma", "b1", "job-9", "ctest", out);
        return ledger.declare("emma", "task", "+1h", "", out);
    };
    store.fail_meta = true;
    CHECK(!declare().ok());
    CHECK(store.writes == 0 && ledger.list("emma").empty());
    store.fail_meta = false;
    store.fail_upsert = true;
    CHECK(!ledger.declare("emma", "build job", "", "kill pid", out).ok());
    CHECK(ledger.list("emma").empty());
    CHECK(!declare().ok());
    CHECK(ledger.list("emma").empty());
    CHECK(audit.entries().empty() && out.id.empty());

    MemoryOwnedStore snapshot = store;
    std::vector<OwnedEntry> rows;
    std::uint64_t next = 0;
    CHECK_OK(snapshot.load(next, rows));
    CHECK(next == 2 && rows.empty());
    OwnedLedger restarted(clock, audit, &snapshot);
    CHECK_OK(restarted.load());
    OwnedEntry later;
    CHECK_OK(restarted.declare("emma", "after restart", "", "", later));
    CHECK(later.id == "own-2");

    store.fail_upsert = false;
    store.writes = 0;
    CHECK_OK(declare());
    CHECK(store.writes == 1 && out.id == "own-1");
    if (ssh) CHECK(out.ssh_host == "b1" && out.ssh_job == "job-9");
    CHECK(ledger.list("emma").size() == 1);
    CHECK_OK(store.load(next, rows));
    CHECK(next == 2 && rows.size() == 1 && rows.front().id == out.id);
}

struct FaultSink final : MemoryAuditSink {
    bool fail = true;
    Status append(const AuditRecord& record) override {
        if (fail) return Status{Code::os, 5, "audit: cannot open test-directory/audit.tsv"};
        return MemoryAuditSink::append(record);
    }
};

// Rowan's #1443 ledger cases. A failed audit undoes a declaration, but a
// release remains effective and reports the recording failure separately.
void audit_outcomes() {
    ManualClock clock;
    FaultStore store;
    FaultSink sink;
    AuditLog audit(clock, &sink);
    OwnedLedger ledger(clock, audit, &store);
    OwnedLedger reopened(clock, audit, &store);
    OwnedEntry out;
    const auto rejected = ledger.declare("emma", "bench run", "+90m", "stop", out);
    CHECK(!rejected.ok() && rejected.os_error == audit_gate::kAuditNotDone);
    CHECK(rejected.what == "nexus_own declare: audit not written (audit: cannot open the audit log); rolled back");
    CHECK(out.id.empty() && ledger.list("emma").empty());
    CHECK_OK(reopened.load());
    CHECK(reopened.list("emma").empty());

    sink.fail = false;
    CHECK_OK(ledger.declare("emma", "bench run", "+90m", "stop", out));
    sink.fail = true;
    const auto released = ledger.release("emma", out.id);
    CHECK(audit_gate::is_done_unrecorded(released));
    CHECK(released.what.find("nexus_own release: done") == 0);
    CHECK(ledger.list("emma").empty());
    CHECK_OK(reopened.load());
    CHECK(reopened.list("emma").empty());

    store.fail_remove = true;
    const auto stuck = ledger.note_ssh_job_started("emma", "b1", "job-9", "ctest", out);
    CHECK(!stuck.ok() && stuck.what.find("rollback failed (remove failed)") != std::string::npos);
    CHECK(stuck.what.find("rolled back") == std::string::npos);
    CHECK_OK(reopened.load());
    CHECK(reopened.list("emma").size() == 1);
    CHECK(ledger.list("emma").size() == 1);
    store.fail_remove = false;
    sink.fail = false;
    CHECK_OK(ledger.note_ssh_job_finished("emma", "b1", "job-9"));
    CHECK_OK(reopened.load());
    CHECK(reopened.list("emma").empty());
    const auto records = sink.all();
    CHECK(!records.empty() && records.back().subject == "own-3");
}

struct SnapshotStore final : MemoryOwnedStore {
    MemoryOwnedStore first;
    bool captured = false;
    Status upsert(const OwnedEntry& entry) override {
        Status s = MemoryOwnedStore::upsert(entry);
        if (s.ok() && !captured) {
            first = *this;
            captured = true;
        }
        return s;
    }
};

}  // namespace

int main(int argc, char** argv) {
    // The standard TLC runner supplies SEED STEPS DATA [--faulty-split].
    const bool trace = argc == 4 || argc == 5;
    const bool split = argc == 5 && std::string(argv[4]) == "--faulty-split";
    if (argc != 1 && (!trace || (argc == 5 && !split))) return 2;
    ManualClock clock;
    if (!trace) {
        declaration_retry(false);
        declaration_retry(true);
        audit_outcomes();
    }
    SnapshotStore store;
    AuditLog audit(clock);
    OwnedLedger before(clock, audit, &store);
    OwnedEntry original;
    CHECK_OK(before.note_ssh_job_started("emma", "vision", "job-99", "build", original));
    CHECK(store.captured);
    if (split) {
        // Recreate the old first write, before the second upsert added the job identity.
        OwnedEntry partial = original;
        partial.ssh_host.clear();
        partial.ssh_job.clear();
        CHECK_OK(store.first.upsert(partial));
    }

    AuditLog fresh_audit(clock);
    OwnedLedger after(clock, fresh_audit, &store.first);
    CHECK_OK(after.load());
    std::ofstream data;
    if (trace) {
        data.open(argv[3]);
        data << "---- MODULE OwnedRestartData ----\nObserved == <<\n";
    }
    auto observe = [&](bool active) {
        const auto rows = after.list("emma");
        const bool same = rows.size() == 1 && rows[0].id == original.id &&
                          rows[0].ssh_host == "vision" && rows[0].ssh_job == "job-99";
        if (trace) {
            data << "  [rows |-> " << rows.size() << ", original |-> " << (same ? "TRUE" : "FALSE")
                 << (active ? "],\n" : "]\n");
        } else {
            CHECK(active ? same : rows.empty());
        }
    };
    observe(true);
    OwnedEntry retry;
    CHECK_OK(after.note_ssh_job_started("emma", "vision", "job-99", "build", retry));
    if (!trace) CHECK(retry.id == original.id);
    observe(true);
    CHECK_OK(after.note_ssh_job_finished("emma", "vision", "job-99"));
    observe(false);
    if (trace) {
        data << ">>\n====\n";
        data.close();
        CHECK(data.good());
        std::printf("records 3\n");
    }
    return check::finish("app_jobs_owned_restart");
}
