// Replay the same request after a failed save. The current pool, a reopened pool
// and the last committed snapshot must agree before and after the retry.
#include "check.h"
#include "jobs/jobs.h"

#include <cstdio>
#include <fstream>
#include <string>

using namespace nexus::app::jobs;

namespace {

struct Caps final : CapabilityChecker {
    bool granted(const std::string&, const std::string& cap) const override { return cap == "reserve.set"; }
};

struct FailOnce final : MemoryReserveStore {
    bool fail = false;
    MemoryReserveStore rejected;
    Status save(int capacity, const std::vector<ReserveLease>& leases) override {
        if (!fail) return MemoryReserveStore::save(capacity, leases);
        fail = false;
        CHECK_OK(rejected.save(capacity, leases));
        return Status{Code::os, 0, "simulated save failure"};
    }
};

ReserveReply status(ReservePool& pool) {
    ReserveRequest req;
    req.action = "status";
    req.owner = "worker";
    ReserveReply reply;
    CHECK_OK(pool.execute(req, reply));
    return reply;
}

bool matches(const ReserveReply& a, const ReserveReply& b) {
    return a.capacity == b.capacity && a.available == b.available && a.has_lease == b.has_lease &&
           (!a.has_lease || (a.your_lease.token == b.your_lease.token &&
                             a.your_lease.expires_unix == b.your_lease.expires_unix));
}

void run(const std::string& action, std::ostream* trace, bool publish_rejected) {
    ManualClock clock;
    AuditLog audit(clock);
    Caps caps;
    FailOnce store;
    ReservePool pool(clock, audit, &store, &caps);
    ReserveRequest req;
    req.owner = "worker";
    req.principal = "operator";
    ReserveReply reply;
    if (action == "renew" || action == "release") {
        req.action = "acquire";
        CHECK_OK(pool.execute(req, reply));
        req.lease = reply.your_lease.token;
    }
    req.action = action;
    if (action == "set") { req.has_slots = true; req.slots = 2; }
    if (action == "renew") { req.has_minutes = true; req.minutes = 30; }

    const auto before = status(pool);
    store.fail = true;
    CHECK(pool.execute(req, reply).code == Code::os);
    CHECK(!store.fail);
    ReservePool reopened(clock, audit, &store, &caps);
    CHECK_OK(reopened.load());
    const auto durable = status(reopened);
    CHECK(matches(before, durable));
    auto live = status(pool);
    if (publish_rejected) {
        // Reverse the fix by observing the candidate that the store refused.
        ReservePool premature(clock, audit, &store.rejected, &caps);
        CHECK_OK(premature.load());
        live = status(premature);
    }
    if (!trace) CHECK(matches(live, durable));
    CHECK_OK(pool.execute(req, reply));
    CHECK_OK(reopened.load());
    const auto saved = status(reopened);
    const auto retried = status(pool);
    if (!trace) {
        CHECK(!matches(before, saved));
        CHECK(matches(retried, saved));
        return;
    }
    // Project the observable capacity, slots, and expiration into the model.
    auto write = [&](const ReserveReply& r) {
        *trace << "<<" << r.capacity << ", " << r.available << ", "
               << (r.has_lease ? r.your_lease.expires_unix - clock.now_seconds() : 0) << ">>";
    };
    *trace << "  [action |-> \"" << action << "\", prior |-> ";
    write(before);
    *trace << ", live |-> ";
    write(live);
    *trace << ", durable |-> ";
    write(durable);
    *trace << ", retried |-> ";
    write(retried);
    *trace << ", saved |-> ";
    write(saved);
    *trace << "]" << (action == "release" ? "\n" : ",\n");
}

}  // namespace

int main(int argc, char** argv) {
    const bool trace = argc == 4 || argc == 5;
    const bool faulty = argc == 5 && std::string(argv[4]) == "--faulty-publish";
    if (argc != 1 && (!trace || (argc == 5 && !faulty))) return 2;
    std::ofstream data;
    if (trace) {
        data.open(argv[3]);
        data << "---- MODULE ReserveSaveData ----\nObserved == <<\n";
    }
    for (const auto* action : {"set", "acquire", "renew", "release"}) run(action, trace ? &data : nullptr, faulty);
    if (trace) {
        data << ">>\n====\n";
        data.close();
        CHECK(data.good());
        std::printf("records 4\n");
    }
    return check::finish("app_jobs_reserve_save");
}
