// Unit test and TLC trace of a restart at the very first durable SSH job row.
// No process, clock or transport is needed. Only the saved store crosses the restart.
#include "check.h"
#include "jobs/jobs.h"

#include <cstdio>
#include <fstream>
#include <string>

using namespace nexus::app::jobs;

namespace {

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
