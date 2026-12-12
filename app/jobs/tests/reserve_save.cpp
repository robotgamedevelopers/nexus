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

// Emma's multi-slot recovery cases (#1386, #1504) use the same pool across
// failed operations. A failed renew must also leave the original lease releasable.
void multi_slot_recovery() {
    ManualClock clock(1700000000);
    AuditLog audit(clock);
    Caps caps;
    FailOnce store;
    ReservePool pool(clock, audit, &store, &caps);
    CHECK_OK(pool.load());
    ReserveReply reply;
    ReserveRequest set;
    set.action = "set";
    set.principal = "operator";
    set.has_slots = true;
    set.slots = 4;
    store.fail = true;
    CHECK(pool.execute(set, reply).code == Code::os);
    CHECK(pool.capacity() == 1);
    CHECK_OK(pool.execute(set, reply));
    CHECK(pool.capacity() == 4);
    set.slots = 2;
    store.fail = true;
    CHECK(pool.execute(set, reply).code == Code::os);
    CHECK(pool.capacity() == 4);

    ReserveRequest acquire;
    acquire.action = "acquire";
    acquire.owner = "worker";
    acquire.has_slots = true;
    acquire.slots = 2;
    store.fail = true;
    CHECK(pool.execute(acquire, reply).code == Code::os);
    CHECK(pool.active_leases().empty());
    CHECK_OK(pool.execute(acquire, reply));
    CHECK(pool.active_leases().size() == 1 && reply.available == 2);
    const auto original = reply.your_lease;
    clock.advance(120);
    ReserveRequest change;
    change.action = "renew";
    change.owner = acquire.owner;
    change.lease = original.token;
    change.has_minutes = true;
    for (const int minutes : {20, 60}) {
        change.minutes = minutes;
        store.fail = true;
        CHECK(pool.execute(change, reply).code == Code::os);
        const auto leases = pool.active_leases();
        CHECK(leases.size() == 1 && leases.front().expires_unix == original.expires_unix);
    }
    change.action = "release";
    change.has_minutes = false;
    store.fail = true;
    CHECK(pool.execute(change, reply).code == Code::os);
    CHECK(pool.active_leases().size() == 1);
    CHECK_OK(pool.execute(change, reply));
    CHECK(pool.active_leases().empty());

    ReserveRequest exclusive;
    exclusive.action = "acquire";
    exclusive.owner = acquire.owner;
    exclusive.has_exclusive = true;
    exclusive.exclusive = true;
    CHECK_OK(pool.execute(exclusive, reply));
    const auto token = reply.your_lease.token;
    // Omitting both fields is an idempotent retry. Explicit slots request
    // shared mode, even when their count equals the entire capacity.
    ReserveRequest retry;
    retry.action = "acquire";
    retry.owner = acquire.owner;
    CHECK_OK(pool.execute(retry, reply));
    CHECK(reply.your_lease.exclusive && reply.your_lease.token == token);
    for (const int slots : {1, 4}) {
        acquire.slots = slots;
        CHECK(pool.execute(acquire, reply).code == Code::invalid);
    }
    ReservePool reopened(clock, audit, &store, &caps);
    CHECK_OK(reopened.load());
    for (auto* current : {&pool, &reopened}) {
        const auto held = status(*current);
        CHECK(held.has_lease && held.your_lease.exclusive && held.your_lease.token == token);
    }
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
    if (!trace) multi_slot_recovery();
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
